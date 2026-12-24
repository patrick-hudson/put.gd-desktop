#include "PaddleEngine.h"
#include "Confinement.h"
#include "OrtLoader.h"
#include "core/PaddleModelManifest.h"
#include "core/TextJobProtocol.h"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPointF>
#include <QSet>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <limits>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <sched.h>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace putgd::ocr {
namespace {

constexpr int64_t kMaxTensorElements = 64ll * 1024 * 1024;
constexpr int64_t kMaxDetMapElements = 4ll * 1024 * 1024;
constexpr int kMaxDictEntries = 65536;

bool isCancelled(const std::atomic<bool>* flag) noexcept {
 return flag && flag->load(std::memory_order_acquire);
}

struct ScopedFd {
 int fd = -1;
 ScopedFd() = default;
 explicit ScopedFd(int raw) : fd(raw) {}
 ~ScopedFd() { reset(); }
 ScopedFd(const ScopedFd&) = delete;
 ScopedFd& operator=(const ScopedFd&) = delete;
 void reset(int raw = -1) {
  if (fd >= 0) ::close(fd);
  fd = raw;
 }
};

bool readRegularFd(int fd, qint64 maxBytes, std::vector<uint8_t>& out, QString& error, const std::atomic<bool>* cancel = nullptr) {
 out.clear();
 if (isCancelled(cancel)) {
  error = QStringLiteral("cancelled");
  return false;
 }
 struct stat st{};
 if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
  error = QStringLiteral("invalid_model_file");
  return false;
 }
 if (maxBytes > 0 && st.st_size > maxBytes) {
  error = QStringLiteral("model_file_too_large");
  return false;
 }
 out.resize(size_t(st.st_size));
 size_t done = 0;
 constexpr size_t kCancelChunkBytes = 64 * 1024;
 while (done < out.size()) {
  if (isCancelled(cancel)) {
   out.clear();
   error = QStringLiteral("cancelled");
   return false;
  }
  const size_t remaining = out.size() - done;
  const size_t step = cancel ? std::min(remaining, kCancelChunkBytes) : remaining;
  const ssize_t n = ::read(fd, out.data() + done, step);
  if (n < 0 && errno == EINTR) continue;
  if (n <= 0) {
   out.clear();
   error = QStringLiteral("model_read_failed");
   return false;
  }
  done += size_t(n);
 }
 return true;
}

// Open and read a regular, non-symlink file safely (O_NOFOLLOW | O_NONBLOCK).
bool readRegularFile(const QString& path, qint64 maxBytes, std::vector<uint8_t>& out, QString& error) {
 out.clear();
 const QByteArray encoded = QFile::encodeName(path);
 if (encoded.isEmpty()) {
  error = QStringLiteral("invalid_model_path");
  return false;
 }
 ScopedFd fd(::open(encoded.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
 if (fd.fd < 0) {
  error = QStringLiteral("cannot_open_model_file");
  return false;
 }
 return readRegularFd(fd.fd, maxBytes, out, error);
}

// Open and read a regular, non-symlink file strictly inside a validated dirFd.
bool readRegularFileAt(int dirFd, const QString& name, qint64 maxBytes, std::vector<uint8_t>& out, QString& error, const std::atomic<bool>* cancel = nullptr) {
 out.clear();
 if (isCancelled(cancel)) {
  error = QStringLiteral("cancelled");
  return false;
 }
 if (dirFd == bundledModelFd) {
  QFile file(QStringLiteral(":/paddle/") + name);
  if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > maxBytes) return false;
  out.resize(size_t(file.size()));
  return file.read(reinterpret_cast<char*>(out.data()), file.size()) == file.size() && !isCancelled(cancel);
 }
 const QByteArray encoded = QFile::encodeName(name);
 if (dirFd < 0 || encoded.isEmpty() || encoded.contains('/')) {
  error = QStringLiteral("invalid_model_path");
  return false;
 }
 ScopedFd fd(::openat(dirFd, encoded.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
 if (fd.fd < 0) {
  error = QStringLiteral("cannot_open_model_file");
  return false;
 }
 return readRegularFd(fd.fd, maxBytes, out, error, cancel);
}

bool validateRegularFileAt(int dirFd, const char* name, qint64 maxBytes, QString& reason) {
 if (dirFd < 0 || !name || !*name) {
  reason = QStringLiteral("empty_path");
  return false;
 }
 ScopedFd fd(::openat(dirFd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
 if (fd.fd < 0) {
  reason = errno == ELOOP ? QStringLiteral("symlink_refused") : QStringLiteral("missing");
  return false;
 }
 struct stat st{};
 const bool ok = ::fstat(fd.fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (maxBytes <= 0 || st.st_size <= maxBytes);
 if (!ok) {
  reason = (!S_ISREG(st.st_mode)) ? QStringLiteral("not_regular_file")
           : (st.st_size <= 0)    ? QStringLiteral("empty_file")
                                  : QStringLiteral("file_too_large");
 }
 return ok;
}

bool pickFirstFileAt(int dirFd,
                     const std::initializer_list<const char*>& names,
                     qint64 maxBytes,
                     QString& foundName,
                     bool& isOrt,
                     QString& detail) {
 QString firstInvalid;
 for (const char* name : names) {
  struct stat lst{};
  if (::fstatat(dirFd, name, &lst, AT_SYMLINK_NOFOLLOW) != 0) continue;
  if (S_ISLNK(lst.st_mode)) {
   if (firstInvalid.isEmpty()) firstInvalid = QStringLiteral("symlink_refused:%1").arg(QLatin1String(name));
   continue;
  }
  QString reason;
  if (validateRegularFileAt(dirFd, name, maxBytes, reason)) {
   foundName = QLatin1String(name);
   isOrt = foundName.endsWith(QLatin1String(".ort"), Qt::CaseInsensitive);
   return true;
  }
  if (firstInvalid.isEmpty()) firstInvalid = QStringLiteral("%1:%2").arg(reason, QLatin1String(name));
 }
 detail = firstInvalid.isEmpty() ? QStringLiteral("missing") : firstInvalid;
 return false;
}

struct DiscoveredModelNames {
 QString detName;
 QString recName;
 QString dictName;
 bool detIsOrt = false;
 bool recIsOrt = false;
};

bool discoverModelNamesAt(int dirFd,
                          DiscoveredModelNames& out,
                          QString& error,
                          qint64 maxModelBytes,
                          qint64 maxDictBytes) {
 out = {};
 error.clear();
 if (dirFd < 0) {
  error = QStringLiteral("model_dir_invalid");
  return false;
 }
 QString detDetail, recDetail, dictDetail;
 if (!pickFirstFileAt(dirFd, {"det.ort", "det.onnx", "ppocrv6_det.ort", "ppocrv6_det.onnx", "ppocrv5_det.ort", "ppocrv5_det.onnx"}, maxModelBytes, out.detName, out.detIsOrt, detDetail)) {
  error = QStringLiteral("det_model_%1").arg(detDetail);
  return false;
 }
 if (!pickFirstFileAt(dirFd, {"rec.ort", "rec.onnx", "ppocrv6_rec.ort", "ppocrv6_rec.onnx", "ppocrv5_en_rec.ort", "ppocrv5_en_rec.onnx", "rec_en.ort", "rec_en.onnx"}, maxModelBytes, out.recName, out.recIsOrt, recDetail)) {
  error = QStringLiteral("rec_model_%1").arg(recDetail);
  return false;
 }
 bool unusedOrt = false;
 if (!pickFirstFileAt(dirFd, {"ppocrv6_rec.yml", "ppocrv6_dict.txt", "ppocrv5_en_dict.txt", "dict.txt", "inference.yml"}, maxDictBytes, out.dictName, unusedOrt, dictDetail)) {
  error = QStringLiteral("dict_%1").arg(dictDetail);
  return false;
 }
 return true;
}

// Grow a decoded code quad by its quiet zone (matching Layout.cpp:grown()).
Quad grownCodeQuad(const Quad& q) {
 QPointF centre;
 for (const auto& p : q) centre += QPointF(p);
 centre /= 4.0;
 Quad out;
 for (int i = 0; i < 4; ++i) {
  const QPointF d = QPointF(q[size_t(i)]) - centre;
  const double length = std::hypot(d.x(), d.y());
  const double grow = length > 0.0 ? (length * 0.12 + 3.0) / length : 0.0;
  out[size_t(i)] = (QPointF(q[size_t(i)]) + d * grow).toPoint();
 }
 return out;
}

QRect quadBounds(const Quad& q) {
 int left = q[0].x(), right = q[0].x(), top = q[0].y(), bottom = q[0].y();
 for (const auto& p : q) {
  left = std::min(left, p.x());
  right = std::max(right, p.x());
  top = std::min(top, p.y());
  bottom = std::max(bottom, p.y());
 }
 return QRect(QPoint(left, top), QPoint(right, bottom));
}

struct MaskedCode {
 Quad grown;
 QRect bounds;
 std::array<float, 3> bgBgr{255.0f, 255.0f, 255.0f};
};

QList<MaskedCode> buildMaskedCodes(const QList<Quad>& codes,
                                   const GreyView& grey,
                                   const ColourView& colour,
                                   const Profile* profile) {
 QList<MaskedCode> out;
 if (codes.isEmpty()) return out;
 const bool useColour = colour.valid() && colour.width == grey.width && colour.height == grey.height;
 const float fallbackBg = float(profile ? std::clamp(profile->background, 0, 255) : 255);
 out.reserve(codes.size());
 for (const auto& q : codes) {
  MaskedCode mc;
  mc.grown = grownCodeQuad(q);
  mc.bounds = quadBounds(mc.grown);
  mc.bgBgr = {fallbackBg, fallbackBg, fallbackBg};
  if (useColour) {
   // Sample border pixels immediately outside the grown quad to match local background color.
   std::vector<uint8_t> sb, sg, sr;
   const auto samplePx = [&](int x, int y) {
    if (x < 0 || x >= colour.width || y < 0 || y >= colour.height) return;
    const uint8_t* p = colour.row(y) + qsizetype(x) * 3;
    sr.push_back(p[0]);
    sg.push_back(p[1]);
    sb.push_back(p[2]);
   };
   const int x0 = std::clamp(mc.bounds.left() - 1, 0, colour.width - 1);
   const int x1 = std::clamp(mc.bounds.right() + 1, 0, colour.width - 1);
   const int y0 = std::clamp(mc.bounds.top() - 1, 0, colour.height - 1);
   const int y1 = std::clamp(mc.bounds.bottom() + 1, 0, colour.height - 1);
   const int stepX = std::max(1, (x1 - x0 + 1) / 16);
   const int stepY = std::max(1, (y1 - y0 + 1) / 16);
   if (mc.bounds.top() - 1 >= 0) {
    for (int x = x0; x <= x1; x += stepX) samplePx(x, y0);
   }
   if (mc.bounds.bottom() + 1 < colour.height) {
    for (int x = x0; x <= x1; x += stepX) samplePx(x, y1);
   }
   if (mc.bounds.left() - 1 >= 0) {
    for (int y = y0; y <= y1; y += stepY) samplePx(x0, y);
   }
   if (mc.bounds.right() + 1 < colour.width) {
    for (int y = y0; y <= y1; y += stepY) samplePx(x1, y);
   }
   if (!sb.empty()) {
    const auto med = [](std::vector<uint8_t>& v) {
     std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
     return float(v[v.size() / 2]);
    };
    mc.bgBgr = {med(sb), med(sg), med(sr)};
   }
  } else if (grey.valid()) {
   // Greyscale-only input (no colour plane): sample border pixels from grey
   // directly so PaddleEngine never requires Tesseract's measure() profile.
   std::vector<uint8_t> sg;
   const auto sampleGrey = [&](int x, int y) {
    if (x < 0 || x >= grey.width || y < 0 || y >= grey.height) return;
    sg.push_back(grey.row(y)[x]);
   };
   const int x0 = std::clamp(mc.bounds.left() - 1, 0, grey.width - 1);
   const int x1 = std::clamp(mc.bounds.right() + 1, 0, grey.width - 1);
   const int y0 = std::clamp(mc.bounds.top() - 1, 0, grey.height - 1);
   const int y1 = std::clamp(mc.bounds.bottom() + 1, 0, grey.height - 1);
   const int stepX = std::max(1, (x1 - x0 + 1) / 16);
   const int stepY = std::max(1, (y1 - y0 + 1) / 16);
   if (mc.bounds.top() - 1 >= 0) {
    for (int x = x0; x <= x1; x += stepX) sampleGrey(x, y0);
   }
   if (mc.bounds.bottom() + 1 < grey.height) {
    for (int x = x0; x <= x1; x += stepX) sampleGrey(x, y1);
   }
   if (mc.bounds.left() - 1 >= 0) {
    for (int y = y0; y <= y1; y += stepY) sampleGrey(x0, y);
   }
   if (mc.bounds.right() + 1 < grey.width) {
    for (int y = y0; y <= y1; y += stepY) sampleGrey(x1, y);
   }
   if (!sg.empty()) {
    std::nth_element(sg.begin(), sg.begin() + sg.size() / 2, sg.end());
    const float v = float(sg[sg.size() / 2]);
    mc.bgBgr = {v, v, v};
   }
  }
  out.append(mc);
 }
 return out;
}

void maskCodesInTensor(const QRect& srcRect,
                       int dstW,
                       int dstH,
                       int paddedW,
                       const std::array<float, 3>& scaleBgr,
                       const std::array<float, 3>& biasBgr,
                       const QList<MaskedCode>& maskedCodes,
                       float* chB,
                       float* chG,
                       float* chR) {
 if (maskedCodes.isEmpty() || srcRect.isEmpty() || dstW <= 0 || dstH <= 0) return;
 const double sx = double(dstW) / double(srcRect.width());
 const double sy = double(dstH) / double(srcRect.height());
 for (const auto& mc : maskedCodes) {
  if (!mc.bounds.intersects(srcRect)) continue;
  std::array<QPointF, 4> corners;
  double top = 0.0, bottom = 0.0;
  for (int i = 0; i < 4; ++i) {
   corners[size_t(i)] = QPointF((double(mc.grown[size_t(i)].x()) - double(srcRect.x())) * sx,
                                (double(mc.grown[size_t(i)].y()) - double(srcRect.y())) * sy);
   if (i == 0) {
    top = bottom = corners[0].y();
   } else {
    top = std::min(top, corners[size_t(i)].y());
    bottom = std::max(bottom, corners[size_t(i)].y());
   }
  }
  const float fillB = mc.bgBgr[0] * scaleBgr[0] + biasBgr[0];
  const float fillG = mc.bgBgr[1] * scaleBgr[1] + biasBgr[1];
  const float fillR = mc.bgBgr[2] * scaleBgr[2] + biasBgr[2];
  const int first = std::max(0, int(std::floor(top)));
  const int last = std::min(dstH - 1, int(std::ceil(bottom)));
  for (int y = first; y <= last; ++y) {
   const double scan = double(y) + 0.5;
   double crossings[4];
   int count = 0;
   for (int i = 0; i < 4; ++i) {
    const auto& a = corners[size_t(i)];
    const auto& b = corners[size_t((i + 1) % 4)];
    if ((a.y() <= scan && b.y() > scan) || (b.y() <= scan && a.y() > scan)) {
     crossings[count++] = a.x() + (scan - a.y()) * (b.x() - a.x()) / (b.y() - a.y());
    }
   }
   for (int i = 1; i < count; ++i) {
    for (int j = i; j > 0 && crossings[j - 1] > crossings[j]; --j) std::swap(crossings[j - 1], crossings[j]);
   }
   const size_t rowOff = size_t(y) * size_t(paddedW);
   for (int i = 0; i + 1 < count; i += 2) {
    const int from = std::max(0, int(std::floor(crossings[i])));
    const int to = std::min(dstW - 1, int(std::ceil(crossings[i + 1])));
    for (int x = from; x <= to; ++x) {
     const size_t idx = rowOff + size_t(x);
     chB[idx] = fillB;
     chG[idx] = fillG;
     chR[idx] = fillR;
    }
   }
  }
 }
}

// Fast half-pixel aligned bilinear resize into NCHW BGR float32 tensor.
// Supports both RGB888 ColourView (preferred when available) and 8-bit GreyView.
struct BilinearLut {
 std::vector<int> x0;
 std::vector<int> x1;
 std::vector<float> wx;
};

BilinearLut buildAxisLut(int srcLen, int dstLen) {
 BilinearLut lut;
 lut.x0.resize(size_t(dstLen));
 lut.x1.resize(size_t(dstLen));
 lut.wx.resize(size_t(dstLen));
 const double scale = double(srcLen) / double(dstLen);
 for (int i = 0; i < dstLen; ++i) {
  const double src = (double(i) + 0.5) * scale - 0.5;
  const int lo = std::clamp(int(std::floor(src)), 0, srcLen - 1);
  const int hi = std::min(lo + 1, srcLen - 1);
  const float w = float(std::clamp(src - double(lo), 0.0, 1.0));
  lut.x0[size_t(i)] = lo;
  lut.x1[size_t(i)] = hi;
  lut.wx[size_t(i)] = w;
 }
 return lut;
}

void resizeBilinearToNchw(const GreyView& grey,
                          const ColourView& colour,
                          const QRect& srcRect,
                          int dstW,
                          int dstH,
                          int paddedW,
                          const std::array<float, 3>& scaleBgr,
                          const std::array<float, 3>& biasBgr,
                          float padValue,
                          const QList<MaskedCode>& maskedCodes,
                          std::vector<float>& out,
                          bool releaseColour = false) {
 const bool useColour = colour.valid() && colour.width == grey.width && colour.height == grey.height;
 const size_t plane = size_t(dstH) * size_t(paddedW);
 out.assign(3 * plane, padValue);
 float* chB = out.data();
 float* chG = out.data() + plane;
 float* chR = out.data() + 2 * plane;

 const BilinearLut xLut = buildAxisLut(srcRect.width(), dstW);
 const BilinearLut yLut = buildAxisLut(srcRect.height(), dstH);
 const int ox = srcRect.x();
 const int oy = srcRect.y();

 if (useColour) {
  int releasedUpTo = oy;
  for (int y = 0; y < dstH; ++y) {
   const int srcY0 = oy + yLut.x0[size_t(y)];
   const int srcY1 = oy + yLut.x1[size_t(y)];
   const uint8_t* row0 = colour.row(srcY0) + qsizetype(ox) * 3;
   const uint8_t* row1 = colour.row(srcY1) + qsizetype(ox) * 3;
   const float wy = yLut.wx[size_t(y)];
   const float wy0 = 1.0f - wy;
   const size_t dstRow = size_t(y) * size_t(paddedW);
   for (int x = 0; x < dstW; ++x) {
    const int x0 = xLut.x0[size_t(x)] * 3;
    const int x1 = xLut.x1[size_t(x)] * 3;
    const float wx = xLut.wx[size_t(x)];
    const float wx0 = 1.0f - wx;
    const float w00 = wy0 * wx0;
    const float w01 = wy0 * wx;
    const float w10 = wy * wx0;
    const float w11 = wy * wx;
    // ColourView is RGB888; PaddleOCR expects BGR channel order.
    const float r = w00 * row0[x0] + w01 * row0[x1] + w10 * row1[x0] + w11 * row1[x1];
    const float g = w00 * row0[x0 + 1] + w01 * row0[x1 + 1] + w10 * row1[x0 + 1] + w11 * row1[x1 + 1];
    const float b = w00 * row0[x0 + 2] + w01 * row0[x1 + 2] + w10 * row1[x0 + 2] + w11 * row1[x1 + 2];
    const size_t idx = dstRow + size_t(x);
    chB[idx] = b * scaleBgr[0] + biasBgr[0];
    chG[idx] = g * scaleBgr[1] + biasBgr[1];
    chR[idx] = r * scaleBgr[2] + biasBgr[2];
   }
   if (releaseColour && colour.done && srcY0 - releasedUpTo >= 128) {
    colour.done(releasedUpTo, srcY0);
    releasedUpTo = srcY0;
   }
  }
  if (releaseColour && colour.done && oy + srcRect.height() > releasedUpTo) {
   colour.done(releasedUpTo, oy + srcRect.height());
  }
 } else {
  for (int y = 0; y < dstH; ++y) {
   const uint8_t* row0 = grey.row(oy + yLut.x0[size_t(y)]) + ox;
   const uint8_t* row1 = grey.row(oy + yLut.x1[size_t(y)]) + ox;
   const float wy = yLut.wx[size_t(y)];
   const float wy0 = 1.0f - wy;
   const size_t dstRow = size_t(y) * size_t(paddedW);
   for (int x = 0; x < dstW; ++x) {
    const int x0 = xLut.x0[size_t(x)];
    const int x1 = xLut.x1[size_t(x)];
    const float wx = xLut.wx[size_t(x)];
    const float wx0 = 1.0f - wx;
    const float v = wy0 * (wx0 * row0[x0] + wx * row0[x1]) + wy * (wx0 * row1[x0] + wx * row1[x1]);
    const size_t idx = dstRow + size_t(x);
    chB[idx] = v * scaleBgr[0] + biasBgr[0];
    chG[idx] = v * scaleBgr[1] + biasBgr[1];
    chR[idx] = v * scaleBgr[2] + biasBgr[2];
   }
  }
 }
 if (!maskedCodes.isEmpty()) {
  maskCodesInTensor(srcRect, dstW, dstH, paddedW, scaleBgr, biasBgr, maskedCodes, chB, chG, chR);
 }
}

// RAII wrappers for ONNX Runtime C API objects (zero leak under ASan on any error path).
template <typename T, void (*ReleaseFn)(const OrtApi*, T*)>
class OrtUnique {
public:
 OrtUnique() = default;
 OrtUnique(const OrtApi* api, T* ptr) : api_(api), ptr_(ptr) {}
 ~OrtUnique() { reset(); }
 OrtUnique(const OrtUnique&) = delete;
 OrtUnique& operator=(const OrtUnique&) = delete;
 OrtUnique(OrtUnique&& other) noexcept : api_(other.api_), ptr_(std::exchange(other.ptr_, nullptr)) {}
 OrtUnique& operator=(OrtUnique&& other) noexcept {
  if (this != &other) {
   reset();
   api_ = other.api_;
   ptr_ = std::exchange(other.ptr_, nullptr);
  }
  return *this;
 }
 void reset(const OrtApi* api = nullptr, T* ptr = nullptr) {
  if (ptr_ && api_) ReleaseFn(api_, ptr_);
  api_ = api;
  ptr_ = ptr;
 }
 T* get() const { return ptr_; }
 explicit operator bool() const { return ptr_ != nullptr; }

private:
 const OrtApi* api_ = nullptr;
 T* ptr_ = nullptr;
};

void releaseEnv(const OrtApi* api, OrtEnv* p) { api->ReleaseEnv(p); }
void releaseSessionOptions(const OrtApi* api, OrtSessionOptions* p) { api->ReleaseSessionOptions(p); }
void releaseSession(const OrtApi* api, OrtSession* p) { api->ReleaseSession(p); }
void releaseMemoryInfo(const OrtApi* api, OrtMemoryInfo* p) { api->ReleaseMemoryInfo(p); }
void releaseArenaCfg(const OrtApi* api, OrtArenaCfg* p) { api->ReleaseArenaCfg(p); }
void releaseRunOptions(const OrtApi* api, OrtRunOptions* p) { api->ReleaseRunOptions(p); }
void releaseValue(const OrtApi* api, OrtValue* p) { api->ReleaseValue(p); }
void releaseTypeInfo(const OrtApi* api, OrtTypeInfo* p) { api->ReleaseTypeInfo(p); }
void releaseTensorInfo(const OrtApi* api, OrtTensorTypeAndShapeInfo* p) { api->ReleaseTensorTypeAndShapeInfo(p); }

using EnvPtr = OrtUnique<OrtEnv, releaseEnv>;
using SessionOptionsPtr = OrtUnique<OrtSessionOptions, releaseSessionOptions>;
using SessionPtr = OrtUnique<OrtSession, releaseSession>;
using MemoryInfoPtr = OrtUnique<OrtMemoryInfo, releaseMemoryInfo>;
using ArenaCfgPtr = OrtUnique<OrtArenaCfg, releaseArenaCfg>;
using RunOptionsPtr = OrtUnique<OrtRunOptions, releaseRunOptions>;
using ValuePtr = OrtUnique<OrtValue, releaseValue>;
using TypeInfoPtr = OrtUnique<OrtTypeInfo, releaseTypeInfo>;
using TensorInfoPtr = OrtUnique<OrtTensorTypeAndShapeInfo, releaseTensorInfo>;

bool checkStatus(const OrtApi* api, OrtStatus* st) {
 if (!st) return true;
 api->ReleaseStatus(st);
 return false;
}

bool sessionIoNames(const OrtApi* api, OrtSession* session, std::string& inputName, std::string& outputName) {
 size_t inCount = 0, outCount = 0;
 if (!checkStatus(api, api->SessionGetInputCount(session, &inCount)) ||
     !checkStatus(api, api->SessionGetOutputCount(session, &outCount)) ||
     inCount != 1 || outCount < 1) {
  return false;
 }
 OrtAllocator* allocator = nullptr;
 if (!checkStatus(api, api->GetAllocatorWithDefaultOptions(&allocator)) || !allocator) return false;
 char* rawIn = nullptr;
 char* rawOut = nullptr;
 if (!checkStatus(api, api->SessionGetInputName(session, 0, allocator, &rawIn)) || !rawIn) return false;
 inputName.assign(rawIn);
 (void)checkStatus(api, api->AllocatorFree(allocator, rawIn));
 if (!checkStatus(api, api->SessionGetOutputName(session, 0, allocator, &rawOut)) || !rawOut) return false;
 outputName.assign(rawOut);
 (void)checkStatus(api, api->AllocatorFree(allocator, rawOut));
 return !inputName.empty() && !outputName.empty();
}

// Validates that session input 0 is a 4D float32 NCHW tensor with C==3 (or dynamic),
// optional expected fixed height (or dynamic), non-zero dimensions, and dynamic width
// when variable-width crops are required (SVTR recognition).
bool validateNchwInput(const OrtApi* api, OrtSession* session, int expectedHeight = 0, bool requireDynamicWidth = false) {
 OrtTypeInfo* rawType = nullptr;
 if (!checkStatus(api, api->SessionGetInputTypeInfo(session, 0, &rawType)) || !rawType) return false;
 TypeInfoPtr typeInfo(api, rawType);
 const OrtTensorTypeAndShapeInfo* tensorInfo = nullptr;
 if (!checkStatus(api, api->CastTypeInfoToTensorInfo(typeInfo.get(), &tensorInfo)) || !tensorInfo) return false;
 ONNXTensorElementDataType elemType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
 if (!checkStatus(api, api->GetTensorElementType(tensorInfo, &elemType)) || elemType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
  return false;
 }
 size_t dimCount = 0;
 if (!checkStatus(api, api->GetDimensionsCount(tensorInfo, &dimCount)) || dimCount != 4) return false;
 std::array<int64_t, 4> dims{};
 if (!checkStatus(api, api->GetDimensions(tensorInfo, dims.data(), dims.size()))) return false;
 if (dims[0] == 0 || (dims[0] > 0 && dims[0] != 1)) return false;
 if (dims[1] == 0 || (dims[1] > 0 && dims[1] != 3)) return false;
 if (dims[2] == 0 || (expectedHeight > 0 && dims[2] > 0 && dims[2] != expectedHeight)) return false;
 if (dims[3] == 0 || (requireDynamicWidth && dims[3] > 0)) return false;
 return true;
}

// Validate that recognizer class count matches the loaded dictionary exactly,
// allowing only the documented trailing space class when the dictionary does
// not already contain a space entry.
bool validRecClassCount(int64_t numClasses, const QStringList& vocab) {
 if (vocab.size() <= 1 || numClasses <= 1) return false;
 const int64_t vocabSize = int64_t(vocab.size());
 if (numClasses == vocabSize) return true;
 return !vocab.contains(QStringLiteral(" ")) && numClasses == vocabSize + 1;
}

bool validateRecOutputMeta(const OrtApi* api, OrtSession* session, const QStringList& vocab) {
 OrtTypeInfo* rawType = nullptr;
 if (!checkStatus(api, api->SessionGetOutputTypeInfo(session, 0, &rawType)) || !rawType) return false;
 TypeInfoPtr typeInfo(api, rawType);
 const OrtTensorTypeAndShapeInfo* tensorInfo = nullptr;
 if (!checkStatus(api, api->CastTypeInfoToTensorInfo(typeInfo.get(), &tensorInfo)) || !tensorInfo) return false;
 ONNXTensorElementDataType elemType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
 if (!checkStatus(api, api->GetTensorElementType(tensorInfo, &elemType)) || elemType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
  return false;
 }
 size_t dimCount = 0;
 if (!checkStatus(api, api->GetDimensionsCount(tensorInfo, &dimCount)) || dimCount != 3) return false;
 std::array<int64_t, 3> dims{};
 if (!checkStatus(api, api->GetDimensions(tensorInfo, dims.data(), dims.size()))) return false;
 if (dims[0] == 0 || (dims[0] > 0 && dims[0] != 1)) return false;
 if (dims[1] == 0) return false;
 if (dims[2] == 0 || (dims[2] > 0 && !validRecClassCount(dims[2], vocab))) return false;
 return true;
}

bool verifyPinnedBytes(const std::vector<uint8_t>& bytes, const PinnedModelFile& expected) {
 if (expected.fileName.isEmpty() || expected.bytes <= 0 || expected.sha256.size() != 64) return false;
 if (qint64(bytes.size()) != expected.bytes) return false;
 const QByteArray actual = QCryptographicHash::hash(
     QByteArrayView(reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size())),
     QCryptographicHash::Sha256).toHex();
 return QString::fromLatin1(actual) == expected.sha256;
}

struct ScopedOrtContext {
 EnvPtr env;
 MemoryInfoPtr memInfo;
 bool useEnvAllocator = false;
};

bool makeOrtContext(const OrtApi* api, const char* tag, bool registerEnvAllocator, ScopedOrtContext& ctx) {
 ctx = {};
 OrtEnv* rawEnv = nullptr;
 if (!checkStatus(api, api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, tag, &rawEnv)) || !rawEnv) return false;
 ctx.env.reset(api, rawEnv);
 OrtMemoryInfo* rawMemInfo = nullptr;
 if (!checkStatus(api, api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &rawMemInfo)) || !rawMemInfo) return false;
 ctx.memInfo.reset(api, rawMemInfo);
 if (registerEnvAllocator) {
  const char* keys[] = {"arena_extend_strategy"};
  const size_t values[] = {1}; // 1 = kSameAsRequested
  OrtArenaCfg* rawArena = nullptr;
  if (checkStatus(api, api->CreateArenaCfgV2(keys, values, 1, &rawArena)) && rawArena) {
   ArenaCfgPtr arenaCfg(api, rawArena);
   if (checkStatus(api, api->CreateAndRegisterAllocator(ctx.env.get(), ctx.memInfo.get(), arenaCfg.get()))) {
    ctx.useEnvAllocator = true;
   }
  }
 }
 return true;
}

bool readAndVerifyModelBytes(int dirFd,
                             const QString& modelName,
                             qint64 maxModelBytes,
                             const PinnedModelFile* expected,
                             std::vector<uint8_t>& bytes,
                             const std::atomic<bool>* cancel = nullptr) {
 bytes.clear();
 if (isCancelled(cancel)) return false;
 QString readErr;
 if (!readRegularFileAt(dirFd, modelName, maxModelBytes, bytes, readErr, cancel)) return false;
 if (isCancelled(cancel)) {
  std::vector<uint8_t>().swap(bytes);
  return false;
 }
 if (expected && !verifyPinnedBytes(bytes, *expected)) {
  std::vector<uint8_t>().swap(bytes);
  return false;
 }
 return !isCancelled(cancel);
}

// RAII deadline watchdog that actively signals cooperative cancellation flags
// and/or terminates in-flight OrtApi::Run() calls via RunOptionsSetTerminate
// when the job's budget expires (Sol Round 1 #3, Round 2 #1 & #5).
// Must be destroyed (and its watcher thread joined) before any watched
// OrtRunOptions, OrtSession, or atomic flag goes out of scope.
class DeadlineWatchdog {
public:
 DeadlineWatchdog(const OrtApi* api,
                  std::vector<OrtRunOptions*> targets,
                  int budgetMs,
                  std::chrono::steady_clock::time_point startedAt,
                  std::atomic<bool>* truncatedFlag = nullptr,
                  std::atomic<bool>* stopFlag = nullptr,
                  const std::function<void(bool)>* onFired = nullptr)
     : api_(api),
       targets_(std::move(targets)),
       truncatedFlag_(truncatedFlag),
       stopFlag_(stopFlag),
       onFired_(onFired) {
  if (budgetMs <= 0) {
   armed_ = true;
   return;
  }
  const bool hasTargets = api_ && !targets_.empty();
  const bool hasFlags = truncatedFlag_ || stopFlag_;
  if (!hasTargets && !hasFlags) {
   armed_ = false;
   return;
  }
  const auto deadline = startedAt + std::chrono::milliseconds(budgetMs);
  if (std::chrono::steady_clock::now() >= deadline) {
   fireTerminate();
   armed_ = true;
   return;
  }
  try {
   thread_ = std::thread([this, deadline] {
    try {
     std::unique_lock<std::mutex> lock(mu_);
     const bool stopped = cv_.wait_until(lock, deadline, [this] { return done_; });
     if (!stopped) {
      fireTerminate();
     }
    } catch (...) {
    }
   });
   armed_ = true;
  } catch (const std::system_error&) {
   armed_ = false;
  }
 }

 ~DeadlineWatchdog() {
  stop();
 }

 DeadlineWatchdog(const DeadlineWatchdog&) = delete;
 DeadlineWatchdog& operator=(const DeadlineWatchdog&) = delete;

 bool armed() const noexcept { return armed_; }
 bool asyncArmed() const noexcept { return thread_.joinable(); }

 void stop() {
  {
   std::lock_guard<std::mutex> lock(mu_);
   done_ = true;
  }
  cv_.notify_one();
  if (thread_.joinable()) {
   thread_.join();
  }
 }

private:
 void fireTerminate() noexcept {
  bool allTerminated = api_ != nullptr && !targets_.empty();
  if (api_) {
   for (OrtRunOptions* opt : targets_) {
    if (!opt || !checkStatus(api_, api_->RunOptionsSetTerminate(opt))) {
     allTerminated = false;
    }
   }
  }
  if (truncatedFlag_) truncatedFlag_->store(true, std::memory_order_release);
  if (stopFlag_) stopFlag_->store(true, std::memory_order_release);
  if (onFired_ && *onFired_) {
   try {
    (*onFired_)(allTerminated);
   } catch (...) {
   }
  }
 }

 const OrtApi* api_ = nullptr;
 std::vector<OrtRunOptions*> targets_;
 std::atomic<bool>* truncatedFlag_ = nullptr;
 std::atomic<bool>* stopFlag_ = nullptr;
 const std::function<void(bool)>* onFired_ = nullptr;
 std::mutex mu_;
 std::condition_variable cv_;
 bool done_ = false;
 bool armed_ = false;
 std::thread thread_;
};

SessionPtr createOrtSessionFromBytes(const OrtApi* api,
                                     OrtEnv* env,
                                     std::vector<uint8_t>& bytes,
                                     bool isOrt,
                                     int intraOpThreads,
                                     bool useEnvAllocator,
                                     bool enableMemPattern,
                                     bool allowSpinning) {
 OrtSessionOptions* rawOpts = nullptr;
 if (!checkStatus(api, api->CreateSessionOptions(&rawOpts)) || !rawOpts) {
  std::vector<uint8_t>().swap(bytes);
  return {};
 }
 SessionOptionsPtr opts(api, rawOpts);

 const bool memPatternOk = enableMemPattern
                               ? checkStatus(api, api->EnableMemPattern(opts.get()))
                               : checkStatus(api, api->DisableMemPattern(opts.get()));
 if (!checkStatus(api, api->SetIntraOpNumThreads(opts.get(), intraOpThreads)) ||
     !checkStatus(api, api->SetInterOpNumThreads(opts.get(), 1)) ||
     !checkStatus(api, api->SetSessionExecutionMode(opts.get(), ORT_SEQUENTIAL)) ||
     !checkStatus(api, api->EnableCpuMemArena(opts.get())) ||
     !memPatternOk ||
     !checkStatus(api, api->SetSessionGraphOptimizationLevel(opts.get(), isOrt ? ORT_DISABLE_ALL : ORT_ENABLE_ALL))) {
  std::vector<uint8_t>().swap(bytes);
  return {};
 }

 (void)checkStatus(api, api->AddSessionConfigEntry(opts.get(), "session.intra_op.allow_spinning", allowSpinning ? "1" : "0"));
 (void)checkStatus(api, api->AddSessionConfigEntry(opts.get(), "session.set_denormal_as_zero", "1"));
 if (useEnvAllocator) {
  (void)checkStatus(api, api->AddSessionConfigEntry(opts.get(), "session.use_env_allocators", "1"));
 }
 if (isOrt) {
  if (!checkStatus(api, api->AddSessionConfigEntry(opts.get(), "session.load_model_format", "ORT"))) {
   std::vector<uint8_t>().swap(bytes);
   return {};
  }
 }

 OrtSession* rawSession = nullptr;
 OrtStatus* st = api->CreateSessionFromArray(env, bytes.data(), bytes.size(), opts.get(), &rawSession);
 // Free raw model bytes immediately after session creation regardless of outcome.
 std::vector<uint8_t>().swap(bytes);
 if (!checkStatus(api, st) || !rawSession) return {};
 return SessionPtr(api, rawSession);
}

bool isYamlDictName(const QString& name) {
 return name.endsWith(QLatin1String(".yml"), Qt::CaseInsensitive) ||
        name.endsWith(QLatin1String(".yaml"), Qt::CaseInsensitive);
}

QString sanitizeAsciiVersion(const QString& raw) {
 QString out;
 out.reserve(std::min<qsizetype>(raw.size(), 64));
 for (const QChar c : raw) {
  if (c.unicode() >= 0x20 && c.unicode() <= 0x7e) {
   out.append(c);
   if (out.size() >= 64) break;
  }
 }
 return out;
}

double boxOverlapSmaller(const QRect& a, const QRect& b) {
 const QRect inter = a.intersected(b);
 if (inter.isEmpty()) return 0.0;
 const double smaller = std::min(double(a.width()) * a.height(), double(b.width()) * b.height());
 return smaller > 0.0 ? double(inter.width()) * inter.height() / smaller : 0.0;
}

bool budgetExpired(int budgetMs, std::chrono::steady_clock::time_point startedAt) {
 if (budgetMs <= 0) return false;
 const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
 return elapsed >= budgetMs;
}

QByteArray readSmallFile(const QString& path) {
 QFile f(path);
 if (!f.open(QIODevice::ReadOnly)) return {};
 return f.read(4096).trimmed();
}

} // namespace

namespace paddle {

bool discoverModels(const QString& modelDir,
                    PaddleModelFiles& out,
                    QString& error,
                    qint64 maxModelBytes,
                    qint64 maxDictBytes) {
 out = {};
 error.clear();
 if (modelDir.isEmpty()) {
  error = QStringLiteral("model_dir_empty");
  return false;
 }
 QString canonicalDir;
 ScopedFd dirFd(openSafeModelDirectory(modelDir, canonicalDir));
 if (dirFd.fd < 0 || canonicalDir.isEmpty()) {
  error = QStringLiteral("model_dir_invalid");
  return false;
 }

 DiscoveredModelNames names;
 if (!discoverModelNamesAt(dirFd.fd, names, error, maxModelBytes, maxDictBytes)) {
  return false;
 }
 out.detPath = canonicalDir + QLatin1Char('/') + names.detName;
 out.recPath = canonicalDir + QLatin1Char('/') + names.recName;
 out.dictPath = canonicalDir + QLatin1Char('/') + names.dictName;
 out.detIsOrt = names.detIsOrt;
 out.recIsOrt = names.recIsOrt;
 return true;
}

QStringList parseDictionary(const QByteArray& bytes) {
 QStringList vocab;
 // Index 0 is always the CTC blank token.
 vocab.append(QString());
 if (bytes.isEmpty()) return vocab;

 // Strip optional UTF-8 BOM.
 qsizetype start = 0;
 if (bytes.size() >= 3 && uint8_t(bytes[0]) == 0xEF && uint8_t(bytes[1]) == 0xBB && uint8_t(bytes[2]) == 0xBF) {
  start = 3;
 }
 const qsizetype total = bytes.size();
 qsizetype pos = start;
 while (pos < total) {
  qsizetype end = bytes.indexOf('\n', pos);
  if (end < 0) end = total;
  qsizetype lineEnd = end;
  if (lineEnd > pos && bytes[lineEnd - 1] == '\r') --lineEnd;
  // Preserve single space tokens; only skip truly empty trailing lines.
  if (lineEnd > pos) {
   vocab.append(QString::fromUtf8(bytes.constData() + pos, lineEnd - pos));
  }
  pos = end + 1;
 }
 return vocab;
}

QStringList parseDictionaryYaml(const QByteArray& bytes) {
 QStringList vocab;
 // Index 0 is always the CTC blank token.
 vocab.append(QString());
 if (bytes.isEmpty()) return vocab;

 qsizetype pos = 0;
 if (bytes.size() >= 3 && uint8_t(bytes[0]) == 0xEF && uint8_t(bytes[1]) == 0xBB && uint8_t(bytes[2]) == 0xBF) {
  pos = 3;
 }

 const auto rtrimAscii = [](QByteArrayView v) -> QByteArrayView {
  qsizetype n = v.size();
  while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\t')) --n;
  return v.first(n);
 };

 bool inPostProcess = false;
 bool inCharDict = false;
 qsizetype dictIndent = -1;
 const qsizetype total = bytes.size();
 while (pos < total) {
  qsizetype end = bytes.indexOf('\n', pos);
  if (end < 0) end = total;
  qsizetype lineEnd = end;
  if (lineEnd > pos && bytes[lineEnd - 1] == '\r') --lineEnd;
  const QByteArrayView line(bytes.constData() + pos, lineEnd - pos);
  pos = end + 1;

  // Measure leading ASCII spaces only so non-ASCII whitespace entries
  // (such as U+3000 ideographic space in PP-OCRv6 inference.yml) are preserved.
  qsizetype indent = 0;
  while (indent < line.size() && line[indent] == ' ') ++indent;
  const QByteArrayView rest = line.sliced(indent);
  if (rest.isEmpty() || rest[0] == '#') continue;

  const auto stripKeyComment = [&](QByteArrayView view) -> QByteArrayView {
   for (qsizetype i = 1; i < view.size(); ++i) {
    if (view[i] == '#' && (view[i - 1] == ' ' || view[i - 1] == '\t')) {
     return rtrimAscii(view.sliced(0, i));
    }
   }
   return rtrimAscii(view);
  };
  if (!inPostProcess) {
   if (indent == 0 && stripKeyComment(rest) == QByteArrayView("PostProcess:")) {
    inPostProcess = true;
   }
   continue;
  }
  if (indent == 0) break;
  if (!inCharDict) {
   if (stripKeyComment(rest) == QByteArrayView("character_dict:")) {
    inCharDict = true;
    dictIndent = indent;
   }
   continue;
  }
  const bool isSeqEntry = rest.startsWith("- ") || rest == QByteArrayView("-") || rest.startsWith("-\t");
  if (indent < dictIndent || (indent == dictIndent && !isSeqEntry)) break;
  // Strict YAML subset check: every non-blank, non-comment line inside
  // `character_dict:` must be a non-empty sequence entry (`- <scalar>`).
  // Bare `-`, `-\t`, or unexpected lines fail closed instead of prematurely
  // terminating or silently shifting class indices (Sol Round 1 #7, Round 2 #4).
  if (!rest.startsWith("- ")) return {};

  // Strip extra ASCII horizontal separator whitespace after `- ` before
  // interpreting the scalar (leaving non-ASCII whitespace like U+3000 intact)
  // so `-  ""`, `-  ''`, and `-  # comment` fail closed (Sol Round 3 #3).
  QByteArrayView rawVal = rest.sliced(2);
  while (!rawVal.isEmpty() && (rawVal.front() == ' ' || rawVal.front() == '\t')) rawVal = rawVal.sliced(1);
  const QByteArrayView trimmedVal = rtrimAscii(rawVal);
  if (trimmedVal.isEmpty()) return {};

  QString decoded;
  if (trimmedVal.front() == '\'') {
   QByteArray unescaped;
   unescaped.reserve(trimmedVal.size());
   bool closed = false;
   qsizetype closeIdx = -1;
   for (qsizetype i = 1; i < trimmedVal.size(); ++i) {
    if (trimmedVal[i] == '\'') {
     if (i + 1 < trimmedVal.size() && trimmedVal[i + 1] == '\'') {
      unescaped.append('\'');
      ++i;
     } else {
      closed = true;
      closeIdx = i;
      break;
     }
    } else {
     unescaped.append(trimmedVal[i]);
    }
   }
   if (!closed) return {};
   // After the closing quote, only optional ASCII whitespace and an optional
   // `# comment` are valid.
   qsizetype tail = closeIdx + 1;
   while (tail < trimmedVal.size() && (trimmedVal[tail] == ' ' || trimmedVal[tail] == '\t')) ++tail;
   if (tail < trimmedVal.size() && trimmedVal[tail] != '#') return {};
   decoded = QString::fromUtf8(unescaped);
  } else if (trimmedVal.front() == '"') {
   QByteArray unescaped;
   unescaped.reserve(trimmedVal.size());
   bool closed = false;
   qsizetype closeIdx = -1;
   for (qsizetype i = 1; i < trimmedVal.size(); ++i) {
    if (trimmedVal[i] == '"') {
     closed = true;
     closeIdx = i;
     break;
    }
    if (trimmedVal[i] == '\\') {
     if (i + 1 >= trimmedVal.size()) return {};
     const char nxt = trimmedVal[++i];
     switch (nxt) {
     case 'n': unescaped.append('\n'); break;
     case 't': unescaped.append('\t'); break;
     case 'r': unescaped.append('\r'); break;
     case '"': unescaped.append('"'); break;
     case '\\': unescaped.append('\\'); break;
     case 'u': {
      if (i + 4 >= trimmedVal.size()) return {};
      uint32_t cp = 0;
      for (int h = 0; h < 4; ++h) {
       const char ch = trimmedVal[++i];
       cp <<= 4;
       if (ch >= '0' && ch <= '9') cp |= uint32_t(ch - '0');
       else if (ch >= 'a' && ch <= 'f') cp |= uint32_t(ch - 'a' + 10);
       else if (ch >= 'A' && ch <= 'F') cp |= uint32_t(ch - 'A' + 10);
       else return {};
      }
      if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) return {};
      unescaped.append(QString(QChar(ushort(cp))).toUtf8());
      break;
     }
     default:
      // Reject unsupported escapes rather than silently dropping the backslash.
      return {};
     }
    } else {
     unescaped.append(trimmedVal[i]);
    }
   }
   if (!closed) return {};
   qsizetype tail = closeIdx + 1;
   while (tail < trimmedVal.size() && (trimmedVal[tail] == ' ' || trimmedVal[tail] == '\t')) ++tail;
   if (tail < trimmedVal.size() && trimmedVal[tail] != '#') return {};
   decoded = QString::fromUtf8(unescaped);
  } else {
   // Unquoted scalar: a leading `#` (e.g. `- # comment`) is a YAML comment
   // leaving an empty entry -> fail closed (literal `#` must be quoted `'- #'`).
   // Strip an inline `# comment` preceded by ASCII whitespace, then trim
   // trailing ASCII spaces/tabs while preserving U+3000.
   if (trimmedVal.front() == '#') return {};
   QByteArrayView unquoted = trimmedVal;
   for (qsizetype i = 1; i < unquoted.size(); ++i) {
    if (unquoted[i] == '#' && (unquoted[i - 1] == ' ' || unquoted[i - 1] == '\t')) {
     unquoted = rtrimAscii(unquoted.sliced(0, i));
     break;
    }
   }
   if (unquoted.isEmpty()) return {};
   decoded = QString::fromUtf8(unquoted.data(), unquoted.size());
  }
  if (decoded.isEmpty()) return {};
  if (vocab.size() > kMaxDictEntries) return {};
  vocab.append(std::move(decoded));
 }
 if (!inCharDict) return {};
 return vocab;
}

bool loadDictionary(const QString& dictPath, QStringList& vocab, QString& error, qint64 maxBytes) {
 vocab.clear();
 error.clear();
 std::vector<uint8_t> raw;
 if (!readRegularFile(dictPath, maxBytes, raw, error)) return false;
 const QByteArray payload(reinterpret_cast<const char*>(raw.data()), qsizetype(raw.size()));
 vocab = isYamlDictName(dictPath) ? parseDictionaryYaml(payload) : parseDictionary(payload);
 if (vocab.size() <= 1) {
  error = QStringLiteral("empty_dictionary");
  return false;
 }
 return true;
}

QSize dbNetInputSize(int width, int height) {
 if (width <= 0 || height <= 0) return {};
 return {std::max(32, int(std::round(double(width) / 32.0)) * 32), std::max(32, int(std::round(double(height) / 32.0)) * 32)};
}

QList<PaddleTile> planTiles(int width, int height, const PaddleOptions& options) {
 QList<PaddleTile> tiles;
 if (width <= 0 || height <= 0) return tiles;

 const int tileMax = std::max(256, options.tileMaxSide);
 const int overlap = std::clamp(options.tileOverlap, 16, tileMax / 4);

 const auto splitAxis = [&](int total) {
  QList<std::pair<int, int>> spans;
  if (total <= tileMax) {
   spans.append({0, total});
   return spans;
  }
  const int stride = std::max(1, tileMax - overlap);
  const int count = int(std::ceil(double(total - overlap) / double(stride)));
  // Give every tile the exact same span length so dbNetInputSize produces one
  // uniform input shape across all tiles (ORT MemPattern reuses one activation
  // buffer instead of allocating multiple per-shape buffers).
  const int uniformLen = std::min(tileMax, int(std::ceil(double(total + (count - 1) * overlap) / double(count))));
  const double step = count > 1 ? double(total - uniformLen) / double(count - 1) : 0.0;
  for (int i = 0; i < count; ++i) {
   const int start = (i + 1 == count) ? std::max(0, total - uniformLen) : int(std::lround(double(i) * step));
   const int end = std::min(total, start + uniformLen);
   spans.append({start, end});
  }
  return spans;
 };

 const auto xSpans = splitAxis(width);
 const auto ySpans = splitAxis(height);
 for (const auto& [y0, y1] : ySpans) {
  for (const auto& [x0, x1] : xSpans) {
   PaddleTile t;
   t.rect = QRect(x0, y0, x1 - x0, y1 - y0);
   t.internalLeft = x0 > 0;
   t.internalRight = x1 < width;
   t.internalTop = y0 > 0;
   t.internalBottom = y1 < height;
   tiles.append(t);
  }
 }
 return tiles;
}

QList<PaddleBox> extractDbNetBoxes(const float* probMap,
                                   int mapWidth,
                                   int mapHeight,
                                   const PaddleTile& tile,
                                   const PaddleOptions& options,
                                   bool* truncated,
                                   int maxBoxesOverride) {
 QList<PaddleBox> boxes;
 if (!probMap || mapWidth <= 0 || mapHeight <= 0 ||
     int64_t(mapWidth) > kMaxDetMapElements / int64_t(mapHeight) ||
     tile.rect.isEmpty()) return boxes;

 const int boxCap = std::max(1, maxBoxesOverride > 0 ? maxBoxesOverride : options.detMaxBoxes);
 boxes.reserve(std::min(boxCap, 256));
 bool heapified = false;
 const auto minScoreHeap = [](const PaddleBox& a, const PaddleBox& b) { return a.score > b.score; };

 const size_t totalPixels = size_t(mapWidth) * size_t(mapHeight);
 std::vector<uint8_t> visited(totalPixels, 0);
 std::vector<int> queue;
 queue.reserve(2048);

 const float thresh = options.detThreshold;
 const float boxThresh = options.detBoxThreshold;
 const double unclipRatio = std::max(0.5, double(options.detUnclipRatio));
 const double scaleX = double(tile.rect.width()) / double(mapWidth);
 const double scaleY = double(tile.rect.height()) / double(mapHeight);
 const int tileW = tile.rect.width();
 const int tileH = tile.rect.height();

 for (int y = 0; y < mapHeight; ++y) {
  for (int x = 0; x < mapWidth; ++x) {
   const int startIdx = y * mapWidth + x;
   if (visited[size_t(startIdx)] || !(probMap[startIdx] > thresh)) continue;

   visited[size_t(startIdx)] = 1;
   queue.clear();
   queue.push_back(startIdx);
   size_t head = 0;

   int minX = x, maxX = x, minY = y, maxY = y;
   int area = 0;
   int exposedEdges = 0;
   double probSum = 0.0;

   while (head < queue.size()) {
    const int idx = queue[head++];
    const int px = idx % mapWidth;
    const int py = idx / mapWidth;
    const float p = probMap[idx];
    if (std::isfinite(p)) probSum += double(p);
    ++area;
    minX = std::min(minX, px);
    maxX = std::max(maxX, px);
    minY = std::min(minY, py);
    maxY = std::max(maxY, py);

    const std::array<std::pair<int, int>, 4> neighbors{{{px - 1, py}, {px + 1, py}, {px, py - 1}, {px, py + 1}}};
    for (const auto& [nx, ny] : neighbors) {
     if (nx < 0 || nx >= mapWidth || ny < 0 || ny >= mapHeight) {
      ++exposedEdges;
      continue;
     }
     const int nidx = ny * mapWidth + nx;
     if (!(probMap[nidx] > thresh)) {
      ++exposedEdges;
      continue;
     }
     if (!visited[size_t(nidx)]) {
      visited[size_t(nidx)] = 1;
      queue.push_back(nidx);
     }
    }
   }

   if (area < 4) continue;
   const int bw = maxX - minX + 1;
   const int bh = maxY - minY + 1;
   if (bw < 2 || bh < 2) continue;

   const double score = probSum / double(area);
   if (score < double(boxThresh)) continue;

   // Stage 0 locked perimeter formula: min(exposedEdges, 2*(bw+bh)).
   const double perimeter = std::max(1.0, std::min(double(exposedEdges), 2.0 * double(bw + bh)));
   const double distance = double(area) * unclipRatio / perimeter;

   const double ux0 = std::max(0.0, double(minX) - distance);
   const double uy0 = std::max(0.0, double(minY) - distance);
   const double ux1 = std::min(double(mapWidth), double(maxX + 1) + distance);
   const double uy1 = std::min(double(mapHeight), double(maxY + 1) + distance);

   const int gx0 = std::clamp(int(std::floor(ux0 * scaleX)), 0, tileW - 1);
   const int gy0 = std::clamp(int(std::floor(uy0 * scaleY)), 0, tileH - 1);
   const int gx1 = std::clamp(int(std::ceil(ux1 * scaleX)) - 1, gx0, tileW - 1);
   const int gy1 = std::clamp(int(std::ceil(uy1 * scaleY)) - 1, gy0, tileH - 1);
   const QRect rect(QPoint(tile.rect.x() + gx0, tile.rect.y() + gy0),
                    QPoint(tile.rect.x() + gx1, tile.rect.y() + gy1));
   if (rect.width() < options.detMinBoxSize || rect.height() < options.detMinBoxSize) continue;

   // DBNet probability maps shrink text kernels inward from the true edge, so
   // check post-unclip proximity to internal tile boundaries rather than raw
   // kernel pixels alone.
   const double edgeTol = std::max(3.0, 0.75 * distance);
   uint8_t edges = PaddleEdgeNone;
   if (tile.internalLeft && ux0 <= edgeTol) edges |= PaddleEdgeLeft;
   if (tile.internalRight && ux1 >= double(mapWidth) - edgeTol) edges |= PaddleEdgeRight;
   if (tile.internalTop && uy0 <= edgeTol) edges |= PaddleEdgeTop;
   if (tile.internalBottom && uy1 >= double(mapHeight) - edgeTol) edges |= PaddleEdgeBottom;
   const PaddleBox candidate{rect, float(score), edges != PaddleEdgeNone, edges};
   if (boxes.size() < boxCap) {
    boxes.append(candidate);
   } else {
    if (truncated) *truncated = true;
    if (!heapified) {
     std::make_heap(boxes.begin(), boxes.end(), minScoreHeap);
     heapified = true;
    }
    if (candidate.score > boxes.front().score) {
     std::pop_heap(boxes.begin(), boxes.end(), minScoreHeap);
     boxes.back() = candidate;
     std::push_heap(boxes.begin(), boxes.end(), minScoreHeap);
    }
   }
  }
 }
 return boxes;
}

QList<PaddleBox> deduplicateTileBoxesBounded(QList<PaddleBox> boxes,
                                             int budgetMs,
                                             std::chrono::steady_clock::time_point startedAt,
                                             bool* truncated) {
 if (boxes.size() <= 1) return boxes;

 // Step 1: Join the pieces of a line that crosses a tile boundary into a
 // single united crop before duplicate suppression and ultra-wide recognition
 // chunking. Y buckets find the boxes of a row and X buckets the ones cut at a
 // tile's top, avoiding all-pairs scans on dense pages.
 // One piece cut at the seam is enough when the two overlap: the other tile can
 // start its box at the next letter, clear of its own edge (#2851).
 const auto stitchHorizontal = [](const PaddleBox& a, const PaddleBox& b) -> bool {
  const bool cutA = a.internalEdges & PaddleEdgeRight, cutB = b.internalEdges & PaddleEdgeLeft;
  if (!cutA && !cutB) return false;
  if (a.rect.left() >= b.rect.left() || a.rect.right() >= b.rect.right()) return false;
  const int overlapY = std::min(a.rect.bottom(), b.rect.bottom()) - std::max(a.rect.top(), b.rect.top()) + 1;
  const int minH = std::max(1, std::min(a.rect.height(), b.rect.height()));
  const int maxH = std::max(a.rect.height(), b.rect.height());
  if (overlapY * 2 < minH || maxH > 2 * minH) return false;
  const int horizGap = b.rect.left() - (a.rect.right() + 1);
  return horizGap < 0 || (cutA && cutB && horizGap <= std::max(8, minH / 2));
 };
 const auto stitchVertical = [](const PaddleBox& a, const PaddleBox& b) -> bool {
  if (!(a.internalEdges & PaddleEdgeBottom) || !(b.internalEdges & PaddleEdgeTop)) return false;
  if (a.rect.top() >= b.rect.top() || a.rect.bottom() >= b.rect.bottom()) return false;
  // Require strict vertical overlap in the tile seam band so separate normal
  // lines cannot merge across a horizontal split.
  if (a.rect.bottom() < b.rect.top()) return false;
  const int overlapX = std::min(a.rect.right(), b.rect.right()) - std::max(a.rect.left(), b.rect.left()) + 1;
  const int minW = std::max(1, std::min(a.rect.width(), b.rect.width()));
  const int maxW = std::max(a.rect.width(), b.rect.width());
  return overlapX * 10 >= minW * 7 && maxW <= 2 * minW;
 };

 std::stable_sort(boxes.begin(), boxes.end(), [](const PaddleBox& a, const PaddleBox& b) {
  if (a.rect.top() != b.rect.top()) return a.rect.top() < b.rect.top();
  return a.rect.left() < b.rect.left();
 });

 constexpr int kBucketSize = 128;
 std::vector<uint8_t> consumed(static_cast<size_t>(boxes.size()), 0);
 std::vector<int> visitStamp(static_cast<size_t>(boxes.size()), 0);
 int visitTick = 0;

 // Rebuild seam-only spatial buckets on each pass so boxes that expand or
 // acquire new internal-edge flags after a merge (e.g. vertical then
 // horizontal stitching) remain accurately indexed for subsequent passes.
 for (int pass = 0; pass < 8; ++pass) {
  if (budgetMs > 0 && budgetExpired(budgetMs, startedAt)) {
   if (truncated) *truncated = true;
   break;
  }
  int maxRight = 0, maxBottom = 0;
  std::vector<int> seamSources;
  for (int i = 0; i < boxes.size(); ++i) {
   if (consumed[size_t(i)]) continue;
   maxRight = std::max(maxRight, boxes[i].rect.right());
   maxBottom = std::max(maxBottom, boxes[i].rect.bottom());
   if (boxes[i].touchesInternalEdge) seamSources.push_back(i);
  }
  if (seamSources.empty()) break;

  const int yBucketCount = std::max(1, maxBottom / kBucketSize + 2);
  const int xBucketCount = std::max(1, maxRight / kBucketSize + 2);
  std::vector<std::vector<int>> rowBuckets(static_cast<size_t>(yBucketCount));
  std::vector<std::vector<int>> topXBuckets(static_cast<size_t>(xBucketCount));
  for (int i = 0; i < boxes.size(); ++i) {
   if (consumed[size_t(i)]) continue;
   {
    const int b0 = std::clamp(boxes[i].rect.top() / kBucketSize, 0, yBucketCount - 1);
    const int b1 = std::clamp(boxes[i].rect.bottom() / kBucketSize, 0, yBucketCount - 1);
    for (int b = b0; b <= b1; ++b) rowBuckets[size_t(b)].push_back(i);
   }
   if (boxes[i].internalEdges & PaddleEdgeTop) {
    const int b0 = std::clamp(boxes[i].rect.left() / kBucketSize, 0, xBucketCount - 1);
    const int b1 = std::clamp(boxes[i].rect.right() / kBucketSize, 0, xBucketCount - 1);
    for (int b = b0; b <= b1; ++b) topXBuckets[size_t(b)].push_back(i);
   }
  }

  bool mergedAny = false;
  for (size_t si = 0; si < seamSources.size(); ++si) {
   if ((si & 63u) == 0u && budgetMs > 0 && budgetExpired(budgetMs, startedAt)) {
    if (truncated) *truncated = true;
    mergedAny = false;
    break;
   }
   const int i = seamSources[si];
   if (consumed[size_t(i)]) continue;
   auto& a = boxes[i];
   int bestJ = -1;
   int bestOverlap = -1;
   bool bestIsHoriz = true;
   bool bestIsRight = true;
   ++visitTick;
   if (a.internalEdges & (PaddleEdgeLeft | PaddleEdgeRight)) {
    const int b0 = std::clamp(a.rect.top() / kBucketSize, 0, yBucketCount - 1);
    const int b1 = std::clamp(a.rect.bottom() / kBucketSize, 0, yBucketCount - 1);
    for (int b = b0; b <= b1; ++b) {
     for (const int j : rowBuckets[size_t(b)]) {
      if (j == i || consumed[size_t(j)] || visitStamp[size_t(j)] == visitTick) continue;
      visitStamp[size_t(j)] = visitTick;
      const bool right = stitchHorizontal(a, boxes[j]);
      if (right || stitchHorizontal(boxes[j], a)) {
       const int ov = std::min(a.rect.bottom(), boxes[j].rect.bottom()) - std::max(a.rect.top(), boxes[j].rect.top()) + 1;
       if (ov > bestOverlap) {
        bestOverlap = ov;
        bestJ = j;
        bestIsHoriz = true;
        bestIsRight = right;
       }
      }
     }
    }
   }
   if (a.internalEdges & PaddleEdgeBottom) {
    ++visitTick;
    const int b0 = std::clamp(a.rect.left() / kBucketSize, 0, xBucketCount - 1);
    const int b1 = std::clamp(a.rect.right() / kBucketSize, 0, xBucketCount - 1);
    for (int b = b0; b <= b1; ++b) {
     for (const int j : topXBuckets[size_t(b)]) {
      if (j == i || consumed[size_t(j)] || visitStamp[size_t(j)] == visitTick) continue;
      visitStamp[size_t(j)] = visitTick;
      if (stitchVertical(a, boxes[j])) {
       const int ov = std::min(a.rect.right(), boxes[j].rect.right()) - std::max(a.rect.left(), boxes[j].rect.left()) + 1;
       if (ov > bestOverlap) {
        bestOverlap = ov;
        bestJ = j;
        bestIsHoriz = false;
       }
      }
     }
    }
   }
   if (bestJ >= 0) {
    const auto& b = boxes[bestJ];
    a.rect = a.rect.united(b.rect);
    a.score = std::max(a.score, b.score);
    if (bestIsHoriz) {
     const uint8_t left = bestIsRight ? a.internalEdges : b.internalEdges, right = bestIsRight ? b.internalEdges : a.internalEdges;
     a.internalEdges = uint8_t((left & ~PaddleEdgeRight) | (right & ~PaddleEdgeLeft));
    } else {
     a.internalEdges = uint8_t((a.internalEdges & ~PaddleEdgeBottom) | (b.internalEdges & ~PaddleEdgeTop));
    }
    a.touchesInternalEdge = (a.internalEdges != PaddleEdgeNone);
    consumed[size_t(bestJ)] = 1;
    mergedAny = true;
   }
  }
  if (!mergedAny) break;
 }

 QList<PaddleBox> stitched;
 stitched.reserve(boxes.size());
 for (int i = 0; i < boxes.size(); ++i) {
  if (!consumed[size_t(i)]) stitched.append(boxes[i]);
 }
 boxes = std::move(stitched);

 // Step 2: Drop a box that lies mostly inside a larger one, using vertical
 // spatial buckets so deduplication stays bounded on dense pages. Never the
 // larger of the two, cut at a seam or not: its text would go unread (#2851).
 std::stable_sort(boxes.begin(), boxes.end(), [](const PaddleBox& a, const PaddleBox& b) {
  const qint64 areaA = qint64(a.rect.width()) * a.rect.height();
  const qint64 areaB = qint64(b.rect.width()) * b.rect.height();
  if (areaA != areaB) return areaA > areaB;
  return a.score > b.score;
 });

 int dedupMaxBottom = 0;
 for (const auto& b : std::as_const(boxes)) dedupMaxBottom = std::max(dedupMaxBottom, b.rect.bottom());
 const int bucketCount = std::max(1, dedupMaxBottom / kBucketSize + 2);
 std::vector<std::vector<int>> buckets(static_cast<size_t>(bucketCount));
 std::vector<int> seenStamp(static_cast<size_t>(boxes.size()), 0);
 int stamp = 0;

 QList<PaddleBox> kept;
 kept.reserve(boxes.size());
 for (int ci = 0; ci < boxes.size(); ++ci) {
  if ((ci & 63) == 0 && budgetMs > 0 && budgetExpired(budgetMs, startedAt)) {
   if (truncated) *truncated = true;
   break;
  }
  const auto& cand = boxes[ci];
  const int b0 = std::clamp(cand.rect.top() / kBucketSize, 0, bucketCount - 1);
  const int b1 = std::clamp(cand.rect.bottom() / kBucketSize, 0, bucketCount - 1);
  ++stamp;
  bool duplicate = false;
  for (int b = b0; b <= b1 && !duplicate; ++b) {
   for (const int idx : buckets[size_t(b)]) {
    if (seenStamp[size_t(idx)] == stamp) continue;
    seenStamp[size_t(idx)] = stamp;
    const auto& k = kept[idx];
    if (!cand.rect.intersects(k.rect)) continue;
    if (boxOverlapSmaller(cand.rect, k.rect) >= 0.65) {
     duplicate = true;
     break;
    }
   }
  }
  if (!duplicate) {
   const int newIdx = int(kept.size());
   kept.append(cand);
   for (int b = b0; b <= b1; ++b) buckets[size_t(b)].push_back(newIdx);
  }
 }
 return kept;
}

QList<PaddleBox> deduplicateTileBoxes(QList<PaddleBox> boxes) {
 return deduplicateTileBoxesBounded(std::move(boxes), 0, {}, nullptr);
}

void widenBoxes(QList<PaddleBox>& boxes, int imageWidth, double share) {
 // By top edge, so each box meets only those that start above its bottom.
 std::vector<int> order(static_cast<size_t>(boxes.size()));
 std::iota(order.begin(), order.end(), 0);
 std::sort(order.begin(), order.end(), [&](int a, int b) { return boxes[a].rect.top() < boxes[b].rect.top(); });
 std::vector<QRect> wide;
 wide.reserve(order.size());
 for (const auto& box : std::as_const(boxes)) {
  const int by = int(std::lround(share * box.rect.height()));
  wide.push_back(QRect(QPoint(std::max(0, box.rect.left() - by), box.rect.top()),
                       QPoint(std::min(imageWidth - 1, box.rect.right() + by), box.rect.bottom())));
 }
 for (size_t i = 0; i < order.size(); ++i) {
  for (size_t j = i + 1; j < order.size() && boxes[order[j]].rect.top() <= boxes[order[i]].rect.bottom(); ++j) {
   const bool ordered = boxes[order[i]].rect.center().x() <= boxes[order[j]].rect.center().x();
   const size_t l = size_t(ordered ? order[i] : order[j]), r = size_t(ordered ? order[j] : order[i]);
   const QRect& left = boxes[int(l)].rect;
   const QRect& right = boxes[int(r)].rect;
   const int overlap = std::min(left.bottom(), right.bottom()) - std::max(left.top(), right.top()) + 1;
   if (overlap * 4 < std::min(left.height(), right.height())) continue;
   // Boxes that already touch keep their own edges.
   const int middle = (left.right() + right.left()) / 2;
   wide[l].setRight(std::min(wide[l].right(), std::max(left.right(), middle)));
   wide[r].setLeft(std::max(wide[r].left(), std::min(right.left(), middle + 1)));
  }
 }
 for (int i = 0; i < boxes.size(); ++i) boxes[i].rect = wide[size_t(i)];
}

int sortReadingOrder(QList<PaddleBox>& boxes, int above) {
 // Step 1: Strict weak ordering by top edge, then left edge.
 std::stable_sort(boxes.begin(), boxes.end(), [](const PaddleBox& a, const PaddleBox& b) {
  if (a.rect.top() != b.rect.top()) return a.rect.top() < b.rect.top();
  if (a.rect.left() != b.rect.left()) return a.rect.left() < b.rect.left();
  return a.rect.height() < b.rect.height();
 });

 // Step 2: Sweep into visual row clusters, then sort strictly by left edge inside each row.
 struct RowCluster {
  int top = 0;
  int bottom = 0;
  QList<PaddleBox> items;
 };
 QList<RowCluster> rows;
 for (const auto& box : std::as_const(boxes)) {
  bool placed = false;
  if (!rows.isEmpty()) {
   auto& row = rows.last();
   const int overlapY = std::min(row.bottom, box.rect.bottom()) - std::max(row.top, box.rect.top()) + 1;
   const int minH = std::max(1, std::min(row.bottom - row.top + 1, box.rect.height()));
   const int rowMid = (row.top + row.bottom) / 2;
   const int boxMid = box.rect.center().y();
   if (overlapY * 2 >= minH || std::abs(boxMid - rowMid) * 2 <= minH) {
    row.items.append(box);
    row.top = std::min(row.top, box.rect.top());
    row.bottom = std::max(row.bottom, box.rect.bottom());
    placed = true;
   }
  }
  if (!placed) {
   rows.append({box.rect.top(), box.rect.bottom(), {box}});
  }
 }

 QList<PaddleBox> ordered;
 ordered.reserve(boxes.size());
 int ready = -1;
 for (auto& row : rows) {
  if (ready < 0 && row.bottom >= above) ready = int(ordered.size());
  std::stable_sort(row.items.begin(), row.items.end(), [](const PaddleBox& a, const PaddleBox& b) {
   if (a.rect.left() != b.rect.left()) return a.rect.left() < b.rect.left();
   return a.rect.top() < b.rect.top();
  });
  for (auto& item : row.items) ordered.append(std::move(item));
 }
 boxes = std::move(ordered);
 return ready < 0 ? int(boxes.size()) : ready;
}

void joinLinePieces(QList<PaddleBox>& boxes) {
 QList<PaddleBox> joined;
 joined.reserve(boxes.size());
 for (const auto& box : std::as_const(boxes)) {
  if (!joined.isEmpty()) {
   auto& line = joined.last();
   const int overlap = std::min(line.rect.bottom(), box.rect.bottom()) - std::max(line.rect.top(), box.rect.top()) + 1;
   const int taller = std::max(line.rect.height(), box.rect.height());
   if (overlap * 10 >= taller * 7 && box.rect.left() >= line.rect.left() && box.rect.left() - line.rect.right() - 1 <= taller * 2 / 5) {
    line.rect = line.rect.united(box.rect);
    line.score = std::max(line.score, box.score);
    continue;
   }
  }
  joined.append(box);
 }
 boxes = std::move(joined);
}

QList<PaddleCtcToken> decodeCtcGreedy(const float* output,
                                      int timesteps,
                                      int numClasses,
                                      const QStringList& vocab) {
 QList<PaddleCtcToken> tokens;
 if (!output || timesteps <= 0 || numClasses <= 1 || vocab.isEmpty()) return tokens;

 // PaddleOCR models with use_space_char=true often have numClasses == vocab.size() + 1
 // (index 0 = blank, 1..N = dict lines, N+1 = space token).
 const int spaceClass = (numClasses == int(vocab.size()) + 1 && !vocab.contains(QStringLiteral(" ")))
                            ? int(vocab.size())
                            : -1;

 // #3098: the classes of the letter O and the digit 0, looked up at the first O.
 int letterClass = -2, zeroClass = -2;

 int prevClass = 0;
 for (int t = 0; t < timesteps; ++t) {
  const float* row = output + size_t(t) * size_t(numClasses);

  // Branchless SIMD-friendly reduction over all classes (cuts 6,906-class CTC
  // decode ~7x by eliminating per-element std::isfinite() branches). Under
  // IEEE-754, NaN at c>0 is ignored by `>` / `<`, while NaN at c=0 or any
  // +/-Inf makes maxVal or minVal non-finite and falls back to the exact scalar
  // loop below.
  float maxVal = row[0];
  float minVal = row[0];
  for (int c = 1; c < numClasses; ++c) {
   const float v = row[c];
   if (v > maxVal) maxVal = v;
   if (v < minVal) minVal = v;
  }

  int bestClass = 0;
  float bestVal = maxVal;
  if (std::isfinite(maxVal) && std::isfinite(minVal)) {
   // Most CTC timesteps are class 0 (blank); check it in O(1) before scanning.
   if (row[0] != maxVal) {
    for (int c = 1; c < numClasses; ++c) {
     if (row[c] == maxVal) {
      bestClass = c;
      break;
     }
    }
   }
  } else {
   bestClass = 0;
   bestVal = -std::numeric_limits<float>::infinity();
   minVal = std::numeric_limits<float>::infinity();
   bool anyFinite = false;
   for (int c = 0; c < numClasses; ++c) {
    const float v = row[c];
    if (!std::isfinite(v)) continue;
    anyFinite = true;
    if (v > bestVal) {
     bestVal = v;
     bestClass = c;
    }
    if (v < minVal) minVal = v;
   }
   if (!anyFinite) {
    prevClass = 0;
    continue;
   }
  }

  if (bestClass == 0) {
   prevClass = 0;
   continue;
  }

  // Compute probability: use directly if already post-Softmax in [0, 1], else apply softmax.
  float prob = bestVal;
  const bool logits = minVal < -0.01f || bestVal > 1.01f;
  if (logits) {
   double denom = 0.0;
   for (int c = 0; c < numClasses; ++c) {
    const float v = row[c];
    if (std::isfinite(v)) denom += std::exp(double(v - bestVal));
   }
   prob = denom > 0.0 ? float(1.0 / denom) : 0.0f;
  }
  prob = std::clamp(prob, 0.0f, 1.0f);
  // Whether an O at this step is at most twice as likely as a 0.
  const auto nearlyZero = [&] {
   if (zeroClass < 0 || zeroClass >= numClasses || !std::isfinite(row[zeroClass])) return false;
   return logits ? bestVal - row[zeroClass] <= std::log(2.0f) : bestVal <= 2.0f * row[zeroClass];
  };

  if (bestClass == prevClass) {
   if (!tokens.isEmpty()) {
    tokens.last().endStep = t + 1;
    if (prob > tokens.last().confidence && bestClass == letterClass) tokens.last().nearlyZero = nearlyZero();
    tokens.last().confidence = std::max(tokens.last().confidence, prob);
   }
   continue;
  }

  prevClass = bestClass;
  QString text;
  if (bestClass > 0 && bestClass < int(vocab.size())) {
   text = vocab.at(bestClass);
  } else if (bestClass == spaceClass) {
   text = QStringLiteral(" ");
  } else {
   // Out-of-range class index: fail safely by skipping.
   continue;
  }
  if (text.isEmpty()) continue;
  bool zero = false;
  if (text == QLatin1String("O")) {
   letterClass = bestClass;
   if (zeroClass == -2) zeroClass = int(vocab.indexOf(QStringLiteral("0")));
   zero = nearlyZero();
  }
  tokens.append({std::move(text), prob, t, t + 1, zero});
 }
 return tokens;
}

QList<PaddleSpanToken> tokensToCropSpans(const QList<PaddleCtcToken>& tokens,
                                         int timesteps,
                                         int recInputWidth,
                                         int recContentWidth,
                                         int cropWidth,
                                         double cropOffsetX) {
 QList<PaddleSpanToken> spans;
 if (tokens.isEmpty() || timesteps <= 0 || recInputWidth <= 0 || recContentWidth <= 0 || cropWidth <= 0) {
  return spans;
 }
 const double resizedPerStep = double(recInputWidth) / double(timesteps);
 const double cropPerResized = double(cropWidth) / double(recContentWidth);
 const double pxPerStep = resizedPerStep * cropPerResized;

 spans.reserve(tokens.size());
 for (const auto& tok : tokens) {
  const double rawX0 = double(tok.startStep) * pxPerStep;
  const double rawX1 = double(tok.endStep) * pxPerStep;
  // Drop tokens that fire completely inside right-padding beyond the real crop.
  if (rawX0 >= double(cropWidth)) continue;
  const double x0 = std::clamp(rawX0, 0.0, double(cropWidth));
  const double x1 = std::clamp(std::max(rawX1, x0 + pxPerStep * 0.25), x0, double(cropWidth));
  spans.append({tok.text, tok.confidence, cropOffsetX + x0, cropOffsetX + x1, pxPerStep, tok.nearlyZero});
 }
 return spans;
}

QList<Word> sliceSpanWords(const QList<PaddleSpanToken>& spans,
                           const QRect& cropRect,
                           const QSize& imageSize,
                           int lineIndex,
                           float minConfidence) {
 QList<Word> words;
 if (spans.isEmpty() || cropRect.isEmpty() || imageSize.width() <= 0 || imageSize.height() <= 0) {
  return words;
 }

 // Flatten/sanitize tokens and split any multi-character token containing whitespace.
 struct Piece {
  QString text;
  float confidence = 0.0f;
  double x0 = 0.0;
  double x1 = 0.0;
  double stepWidth = 1.0;
  bool whitespace = false;
  bool nearlyZero = false;
 };
 QList<Piece> pieces;
 pieces.reserve(spans.size());
 for (const auto& s : spans) {
  const QString clean = textjob::sanitizeText(s.text);
  if (clean.isEmpty()) continue;
  if (clean.trimmed().isEmpty()) {
   pieces.append({QString(), s.confidence, s.x0, s.x1, s.stepWidth, true});
   continue;
  }
  // Common fast path: single non-whitespace token (no internal spaces).
  bool hasSpace = false;
  for (const QChar c : clean) {
   if (c.isSpace()) {
    hasSpace = true;
    break;
   }
  }
  if (!hasSpace) {
   pieces.append({clean, s.confidence, s.x0, s.x1, s.stepWidth, false, s.nearlyZero});
   continue;
  }
  // Rare case: token itself contains internal whitespace; partition span proportionally.
  const double totalLen = double(clean.size());
  const double spanW = std::max(0.0, s.x1 - s.x0);
  int i = 0;
  while (i < clean.size()) {
   if (clean[i].isSpace()) {
    int j = i + 1;
    while (j < clean.size() && clean[j].isSpace()) ++j;
    pieces.append({QString(), s.confidence, s.x0 + spanW * (double(i) / totalLen), s.x0 + spanW * (double(j) / totalLen), s.stepWidth, true});
    i = j;
   } else {
    int j = i + 1;
    while (j < clean.size() && !clean[j].isSpace()) ++j;
    pieces.append({clean.mid(i, j - i), s.confidence, s.x0 + spanW * (double(i) / totalLen), s.x0 + spanW * (double(j) / totalLen), s.stepWidth, false});
    i = j;
   }
  }
 }

 // Estimate median intra-word center-to-center pitch for gap splitting.
 // Exclude wide gaps themselves so sparse lines (e.g. two distant single-char
 // tokens) fall back to the line-height estimate instead of inflating pitch.
 const double lineH = double(cropRect.height());
 std::vector<double> pitches;
 for (int i = 1; i < pieces.size(); ++i) {
  if (pieces[i - 1].whitespace || pieces[i].whitespace) continue;
  const double edgeGap = pieces[i].x0 - pieces[i - 1].x1;
  const double cPrev = 0.5 * (pieces[i - 1].x0 + pieces[i - 1].x1);
  const double cCurr = 0.5 * (pieces[i].x0 + pieces[i].x1);
  const double d = cCurr - cPrev;
  if (d > 0.0 && d <= 1.0 * lineH && edgeGap < 0.65 * lineH) {
   pitches.push_back(d);
  }
 }
 double medianPitch = 0.55 * lineH;
 if (!pitches.empty()) {
  std::nth_element(pitches.begin(), pitches.begin() + pitches.size() / 2, pitches.end());
  medianPitch = pitches[pitches.size() / 2];
 }

 // Group pieces into words, splitting on explicit whitespace OR wide visual gaps.
 QList<QList<Piece>> groups;
 QList<Piece> current;
 const auto flushGroup = [&] {
  if (!current.isEmpty()) {
   groups.append(std::move(current));
   current.clear();
  }
 };

 const double edgeGapThreshold = std::max(0.65 * lineH, 1.5 * medianPitch);
 const double centerGapThreshold = std::max(0.95 * lineH, 2.2 * medianPitch);

 for (const auto& p : std::as_const(pieces)) {
  if (p.whitespace) {
   flushGroup();
   continue;
  }
  if (!current.isEmpty()) {
   const auto& prev = current.last();
   const double edgeGap = p.x0 - prev.x1;
   const double centerGap = 0.5 * (p.x0 + p.x1) - 0.5 * (prev.x0 + prev.x1);
   if (edgeGap >= edgeGapThreshold && centerGap >= centerGapThreshold) {
    flushGroup();
   }
  }
  current.append(p);
 }
 flushGroup();

 if (groups.isEmpty()) return words;

 // #3098: in a word of digits, an O the model took for a 0 almost as readily is a 0 ("O08"). An O it was sure of stays
 // ("O365"), and so does one beside another letter.
 for (auto& group : groups) {
  bool number = false;
  for (const auto& piece : std::as_const(group)) {
   if (piece.nearlyZero) continue;
   const auto letter = std::any_of(piece.text.cbegin(), piece.text.cend(), [](QChar c) { return c.isLetter() || c.isSurrogate(); });
   if (letter) { number = false; break; }
   number |= std::any_of(piece.text.cbegin(), piece.text.cend(), [](QChar c) { return c.isDigit(); });
  }
  if (number) for (auto& piece : group) if (piece.nearlyZero) piece.text = QStringLiteral("0");
 }

 // #3783: on a line without East-Asian script, PaddleOCR's multilingual model
 // occasionally emits fullwidth ASCII punctuation (e.g. "bind_ip：10.44.12.8",
 // "emil@buildbox：~$", "log.info(\"ok\"）"). Fold non-alphanumeric U+FF01..U+FF5E
 // to plain ASCII, keeping paired regex examples such as "[:：]" intact and
 // leaving every CJK/Korean line untouched.
 const auto isEastAsian = [](char32_t c) {
  return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x2E80 && c <= 0x2FDF) ||
         (c >= 0x3000 && c <= 0x30FF) || (c >= 0x3100 && c <= 0x318F) ||
         (c >= 0x31F0 && c <= 0x31FF) || (c >= 0x3400 && c <= 0x4DBF) ||
         (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) ||
         (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF65 && c <= 0xFF9F) ||
         (c >= 0x20000 && c <= 0x2FA1F);
 };
 bool eastAsianLine = false;
 for (const auto& group : std::as_const(groups)) {
  for (const auto& piece : group) {
   for (const char32_t c : piece.text.toUcs4()) {
    if (isEastAsian(c)) { eastAsianLine = true; break; }
   }
   if (eastAsianLine) break;
  }
  if (eastAsianLine) break;
 }
 if (!eastAsianLine) {
  for (auto& group : groups) {
   QChar prevOrig;
   for (int k = 0; k < group.size(); ++k) {
    auto& text = group[k].text;
    for (int i = 0; i < text.size(); ++i) {
     const QChar cur = text[i];
     const ushort u = cur.unicode();
     const QChar next = i + 1 < text.size() ? text[i + 1] : (k + 1 < group.size() && !group[k + 1].text.isEmpty() ? group[k + 1].text.front() : QChar());
     if (u >= 0xFF01 && u <= 0xFF5E && !cur.isLetterOrNumber()) {
      const QChar ascii(u - 0xFEE0);
      if (prevOrig != ascii && next != ascii) text[i] = ascii;
     }
     prevOrig = cur;
    }
   }
  }
 }

 const int gy0 = std::clamp(cropRect.top(), 0, imageSize.height() - 1);
 const int gy1 = std::clamp(cropRect.bottom(), gy0, imageSize.height() - 1);
 const double cropW = double(cropRect.width());

 // Convert each word group into tight source-pixel Word + Symbol boxes.
 double prevWordRight = 0.0;
 for (int g = 0; g < groups.size(); ++g) {
  const auto& grp = groups[g];
  double nextWordLeft = cropW;
  if (g + 1 < groups.size()) {
   const auto& nextGrp = groups[g + 1];
   const double curLastCenter = 0.5 * (grp.last().x0 + grp.last().x1);
   const double nextFirstCenter = 0.5 * (nextGrp.first().x0 + nextGrp.first().x1);
   nextWordLeft = std::clamp(0.5 * (curLastCenter + nextFirstCenter), 0.0, cropW);
  }

  Word word;
  word.line = lineIndex;
  word.lineHeight = cropRect.height();
  double confSum = 0.0;
  double wordRight = prevWordRight;

  for (int k = 0; k < grp.size(); ++k) {
   const auto& tok = grp[k];
   const double c = 0.5 * (tok.x0 + tok.x1);
   const double edgePad = 0.5 * std::min(tok.stepWidth, lineH * 0.4);

   double symLeft = 0.0;
   if (k == 0) {
    symLeft = std::max(prevWordRight, tok.x0 - edgePad);
   } else {
    const double prevC = 0.5 * (grp[k - 1].x0 + grp[k - 1].x1);
    symLeft = 0.5 * (prevC + c);
   }
   double symRight = cropW;
   if (k + 1 == grp.size()) {
    symRight = std::min(nextWordLeft, tok.x1 + edgePad);
   } else {
    const double nextC = 0.5 * (grp[k + 1].x0 + grp[k + 1].x1);
    symRight = 0.5 * (c + nextC);
   }
   symLeft = std::clamp(symLeft, 0.0, cropW);
   symRight = std::clamp(std::max(symRight, symLeft + 1.0), symLeft, cropW);
   wordRight = std::max(wordRight, symRight);

   const int gx0 = std::clamp(cropRect.left() + int(std::floor(symLeft)), 0, imageSize.width() - 1);
   const int gx1 = std::clamp(cropRect.left() + int(std::ceil(symRight)) - 1, gx0, imageSize.width() - 1);
   const QRect symRect(QPoint(gx0, gy0), QPoint(gx1, gy1));

   Symbol sym;
   sym.rect = symRect;
   sym.confidence = std::clamp(tok.confidence * 100.0f, 0.0f, 100.0f);
   sym.length = int(tok.text.size());

   word.text += tok.text;
   word.symbols.append(sym);
   word.rect = word.rect.isEmpty() ? symRect : word.rect.united(symRect);
   confSum += double(tok.confidence);
  }

  prevWordRight = wordRight;
  const float meanProb = float(confSum / double(grp.size()));
  if (word.text.isEmpty() || word.rect.isEmpty() || meanProb < minConfidence) continue;
  word.confidence = std::clamp(meanProb * 100.0f, 0.0f, 100.0f);
  words.append(std::move(word));
 }
 return words;
}

QList<Word> sliceLineWords(const QList<PaddleCtcToken>& tokens,
                           int timesteps,
                           int recInputWidth,
                           int recContentWidth,
                           const QRect& cropRect,
                           const QSize& imageSize,
                           int lineIndex,
                           float minConfidence) {
 const auto spans = tokensToCropSpans(tokens, timesteps, recInputWidth, recContentWidth, cropRect.width(), 0.0);
 return sliceSpanWords(spans, cropRect, imageSize, lineIndex, minConfidence);
}

int physicalCoreCount(int maxCores) {
 const int cap = std::max(1, maxCores);
 cpu_set_t set;
 CPU_ZERO(&set);
 QList<int> allowed;
 if (::sched_getaffinity(0, sizeof set, &set) == 0) {
  for (int c = 0; c < CPU_SETSIZE; ++c) {
   if (CPU_ISSET(c, &set)) allowed.append(c);
  }
 }
 if (!allowed.isEmpty()) {
  QSet<QByteArray> cores;
  bool allTopology = true;
  for (const int cpu : std::as_const(allowed)) {
   const QString base = QStringLiteral("/sys/devices/system/cpu/cpu%1/topology/").arg(cpu);
   const QByteArray pkg = readSmallFile(base + QStringLiteral("physical_package_id"));
   const QByteArray core = readSmallFile(base + QStringLiteral("core_id"));
   if (pkg.isEmpty() || core.isEmpty()) {
    allTopology = false;
    break;
   }
   cores.insert(pkg + '/' + core);
  }
  if (allTopology && !cores.isEmpty()) {
   return std::clamp(int(cores.size()), 1, cap);
  }
  return std::clamp(int(allowed.size()), 1, cap);
 }
 const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
 return std::clamp(int(hw), 1, cap);
}

} // namespace paddle

struct PaddleEngine::WarmState {
 // Declaration order guarantees reverse destruction:
 // detSession -> ortCtx -> ownedRuntime -> ownedDirFd -> ownedReadLockFd.
 // Sharing one OrtEnv across det and rec prevents concurrent CreateEnv()
 // OpSchemaRegistry collisions on ONNX Runtime 1.21 while detSession is still
 // destroyed before rec inference runs.
 ScopedFd ownedReadLockFd;
 ScopedFd ownedDirFd;
 int dirFd = -1;
 DiscoveredModelNames modelNames;
 QStringList vocab;
 OrtRuntime ownedRuntime;
 const OrtRuntime* rt = nullptr;
 ScopedOrtContext ortCtx;
 SessionPtr detSession;
 std::string detInName;
 std::string detOutName;
 int workerCount = 1;
 qint64 detStartMs = 0;
 bool ok = false;
};

PaddleEngine::PaddleEngine(PaddleOptions options) : options_(std::move(options)) {}

PaddleEngine::~PaddleEngine() {
 joinWarm(/*cancel=*/true);
 warmState_.reset();
}

void PaddleEngine::joinWarm(bool cancel) {
 if (cancel) {
  warmCancel_.store(true, std::memory_order_release);
 }
 if (warmThread_.joinable()) {
  warmThread_.join();
 }
}

std::unique_ptr<PaddleEngine::WarmState> PaddleEngine::prepareWarmState(const std::atomic<bool>* cancel) {
 auto st = std::make_unique<WarmState>();
 if (isCancelled(cancel)) return st;
 st->workerCount = options_.intraOpThreads > 0
                       ? std::clamp(options_.intraOpThreads, 1, 6)
                       : paddle::physicalCoreCount(6);

 QElapsedTimer startClock;
 startClock.start();

 // 1. Open/pin the model directory descriptor and discover model files strictly
 //    via openat() without re-resolving modelDir by pathname.
 int dirFd = options_.modelDirFd;
 if (dirFd == bundledModelFd && !options_.requirePinnedManifest) return st;
 if (dirFd == -1) {
  QString canonicalDir;
  int lockFd = -1;
  st->ownedDirFd.reset(openSafeModelDirectory(options_.modelDir, canonicalDir, &lockFd));
  st->ownedReadLockFd.reset(lockFd);
  dirFd = st->ownedDirFd.fd;
 }
 st->dirFd = dirFd;
 if ((dirFd < 0 && dirFd != bundledModelFd) || isCancelled(cancel)) return st;

 QString modelErr;
 if (options_.requirePinnedManifest) {
  if (options_.expectedDet.fileName.isEmpty() || options_.expectedRec.fileName.isEmpty() || options_.expectedDict.fileName.isEmpty()) {
   return st;
  }
  st->modelNames.detName = options_.expectedDet.fileName;
  st->modelNames.recName = options_.expectedRec.fileName;
  st->modelNames.dictName = options_.expectedDict.fileName;
  st->modelNames.detIsOrt = false;
  st->modelNames.recIsOrt = false;
  if (!options_.expectedLicense.fileName.isEmpty()) {
   std::vector<uint8_t> licRaw;
   if (!readRegularFileAt(dirFd, options_.expectedLicense.fileName, options_.maxDictBytes, licRaw, modelErr, cancel) ||
       isCancelled(cancel) ||
       !verifyPinnedBytes(licRaw, options_.expectedLicense)) {
    return st;
   }
  }
 } else {
  if (!discoverModelNamesAt(dirFd, st->modelNames, modelErr, options_.maxModelBytes, options_.maxDictBytes)) {
   return st;
  }
 }
 if (isCancelled(cancel)) return st;

 {
  std::vector<uint8_t> dictRaw;
  if (!readRegularFileAt(dirFd, st->modelNames.dictName, options_.maxDictBytes, dictRaw, modelErr, cancel)) {
   return st;
  }
  if (isCancelled(cancel)) return st;
  if (options_.requirePinnedManifest && !verifyPinnedBytes(dictRaw, options_.expectedDict)) {
   return st;
  }
  const QByteArray payload(reinterpret_cast<const char*>(dictRaw.data()), qsizetype(dictRaw.size()));
  st->vocab = isYamlDictName(st->modelNames.dictName)
                  ? paddle::parseDictionaryYaml(payload)
                  : paddle::parseDictionary(payload);
  if (st->vocab.size() <= 1 || isCancelled(cancel)) return st;
 }

 // 2. Load ONNX Runtime lazily via dlopen.
 if (options_.ortCandidates.isEmpty()) {
  st->rt = &OrtRuntime::shared();
 } else {
  st->ownedRuntime = OrtRuntime::load(options_.ortCandidates);
  st->rt = &st->ownedRuntime;
 }
 if (isCancelled(cancel) || !st->rt || !st->rt->available() || !st->rt->api()) return st;
 const OrtApi* api = st->rt->api();

 // 3. Initialize one shared OrtEnv + DBNet detSession with kSameAsRequested arena and intra_op = workerCount.
 if (!makeOrtContext(api, "putgd-paddle", /*registerEnvAllocator=*/true, st->ortCtx)) return st;
 if (isCancelled(cancel)) return st;
 std::vector<uint8_t> detBytes;
 if (!readAndVerifyModelBytes(dirFd, st->modelNames.detName, options_.maxModelBytes,
                              options_.requirePinnedManifest ? &options_.expectedDet : nullptr, detBytes, cancel)) {
  return st;
 }
 if (isCancelled(cancel)) return st;
 if (options_.testHooks && options_.testHooks->onWarmBeforeDetSession) {
  options_.testHooks->onWarmBeforeDetSession(cancel);
  if (isCancelled(cancel)) return st;
 }
 st->detSession = createOrtSessionFromBytes(api, st->ortCtx.env.get(), detBytes, st->modelNames.detIsOrt,
                                            st->workerCount, st->ortCtx.useEnvAllocator,
                                            /*enableMemPattern=*/true, /*allowSpinning=*/true);
 st->detStartMs = startClock.elapsed();
 if (isCancelled(cancel) || !st->detSession) {
  st->detSession.reset();
  return st;
 }
 if (!sessionIoNames(api, st->detSession.get(), st->detInName, st->detOutName) ||
     !validateNchwInput(api, st->detSession.get())) {
  st->detSession.reset();
  return st;
 }
 st->ok = true;
 if (options_.testHooks && options_.testHooks->onWarmDone) {
  options_.testHooks->onWarmDone();
 }
 return st;
}

void PaddleEngine::preWarm() {
 if (warmStarted_) return;
 warmStarted_ = true;
 warmCancel_.store(false, std::memory_order_release);
 try {
  warmThread_ = std::thread([this] {
   try {
    warmState_ = prepareWarmState(&warmCancel_);
   } catch (...) {
    warmState_.reset();
   }
  });
 } catch (const std::system_error&) {
  try {
   warmState_ = prepareWarmState(&warmCancel_);
  } catch (...) {
   warmState_.reset();
  }
 }
}

void PaddleEngine::warmStart(const JobOptions& options, std::chrono::steady_clock::time_point startedAt) {
 Q_UNUSED(options);
 Q_UNUSED(startedAt);
 preWarm();
}

BackendOutput PaddleEngine::recognize(const BackendInput& input) {
 BackendOutput out;
 if (!input.image.valid() || !input.options) {
  joinWarm(/*cancel=*/true);
  warmState_.reset();
  warmStarted_ = false;
  out.error = QStringLiteral("input_excessive");
  return out;
 }

 const auto& image = input.image;
 const auto& jobOpts = *input.options;
 const QList<Quad> emptyCodes;
 const auto& codes = input.codes ? *input.codes : emptyCodes;
 const QSize imageSize(image.width, image.height);

 // 1. Validate requested languages against PP-OCRv6 Tiny's genuine dictionary
 //    coverage (English, Simplified Chinese, and covered Latin-script languages),
 //    matching TextEngine::start()'s language contract.
 const QStringList& requested = jobOpts.languages;
 if (requested.isEmpty() || requested.size() > textjob::maximumLanguages) {
  joinWarm(/*cancel=*/true);
  warmState_.reset();
  warmStarted_ = false;
  out.error = QStringLiteral("language_unavailable");
  out.failedLanguage = requested.value(textjob::maximumLanguages);
  return out;
 }
 for (const auto& lang : requested) {
  if (!textjob::validLanguage(lang) || requested.count(lang) > 1) {
   joinWarm(/*cancel=*/true);
   warmState_.reset();
   warmStarted_ = false;
   out.error = QStringLiteral("language_unavailable");
   out.failedLanguage = lang;
   return out;
  }
 }
 QStringList supported;
 QStringList unsupported;
 for (const auto& lang : requested) {
  if (paddleManifest::supportsLanguage(lang.toLatin1().constData())) {
   supported.append(lang);
  } else {
   unsupported.append(lang);
  }
 }
 if (jobOpts.strictLanguages && !unsupported.isEmpty()) {
  joinWarm(/*cancel=*/true);
  warmState_.reset();
  warmStarted_ = false;
  out.error = QStringLiteral("language_unavailable");
  out.failedLanguage = unsupported.first();
  return out;
 }
 if (supported.isEmpty()) {
  joinWarm(/*cancel=*/true);
  warmState_.reset();
  warmStarted_ = false;
  out.error = QStringLiteral("language_unavailable");
  out.failedLanguage = requested.first();
  return out;
 }
 out.used = std::move(supported);
 out.skipped = std::move(unsupported);

 // 2. Consume pre-warmed ORT runtime, dictionary, and detSession (or initialize synchronously).
 // Actively signal warmCancel_ if the recognition budget expires BEFORE or
 // DURING the join, then re-check the live deadline after joining (Sol Round 2 #1).
 if (warmThread_.joinable()) {
  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   joinWarm(/*cancel=*/true);
  } else {
   DeadlineWatchdog warmWatch(nullptr, {}, jobOpts.budgetMs, input.startedAt, nullptr, &warmCancel_);
   if (jobOpts.budgetMs > 0 && !warmWatch.armed()) {
    joinWarm(/*cancel=*/true);
    warmState_.reset();
    warmStarted_ = false;
    out.error = QStringLiteral("engine_unavailable");
    return out;
   }
   joinWarm(/*cancel=*/false);
  }
 }
 std::unique_ptr<WarmState> warm = std::move(warmState_);
 warmStarted_ = false;
 if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
  out.truncated = true;
  return out;
 }
 if (!warm) {
  std::atomic<bool> syncWarmCancel{false};
  DeadlineWatchdog syncWarmWatch(nullptr, {}, jobOpts.budgetMs, input.startedAt, nullptr, &syncWarmCancel);
  if (jobOpts.budgetMs > 0 && !syncWarmWatch.armed()) {
   out.error = QStringLiteral("engine_unavailable");
   return out;
  }
  warm = prepareWarmState(&syncWarmCancel);
  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   out.truncated = true;
   return out;
  }
 }
 if (!warm || !warm->ok || !warm->rt || !warm->rt->api() || !warm->detSession) {
  out.error = QStringLiteral("engine_unavailable");
  return out;
 }

 const OrtApi* api = warm->rt->api();
 const int dirFd = warm->dirFd;
 const auto& modelNames = warm->modelNames;
 const auto& vocab = warm->vocab;
 const int workerCount = warm->workerCount;
 const qint64 detStartMs = warm->detStartMs;

 const QString ver = warm->rt->version().isEmpty()
                         ? QStringLiteral("PaddleOCR/ORT")
                         : QStringLiteral("PaddleOCR/ORT ") + warm->rt->version();
 out.engineVersion = sanitizeAsciiVersion(ver);
 // Keep all recognized words in unfiltered candidates (for Quick redact) while
 // filtering low-confidence words out of copied text separately.
 out.minCopyConfidence = std::clamp(options_.recMinConfidence * 100.0f, 0.0f, 100.0f);

 // Precompute grown decoded-code masks applied during preprocessing in both det and rec.
 const QList<MaskedCode> maskedCodes = buildMaskedCodes(codes, image, jobOpts.colour, input.profile);
 const bool releaseColourPages = jobOpts.colour.done && qint64(image.width) * image.height >= 4000000;

 // 3. Plan detection tiles and prepare background recSession preload.
 const QList<PaddleTile> tiles = paddle::planTiles(image.width, image.height, options_);
 out.recognition.banded = tiles.size() > 1;
 out.recognition.bands = int(tiles.size());
 out.recognition.parts = int(tiles.size());
 out.recognition.panels = 1;
 out.recognition.threads = workerCount;

 const int recH = std::max(8, options_.recHeight);

 struct RecPrepared {
  // Declared after `warm` so recSession is always destroyed before warm->ortCtx.
  SessionPtr recSession;
  std::string recInName;
  std::string recOutName;
  bool useSharedSession = false;
  qint64 initMs = 0;
  bool ok = false;
 };

 const auto prepareRecSession = [&](const std::atomic<bool>* cancel) -> RecPrepared {
  RecPrepared rec;
  if (isCancelled(cancel)) return rec;
  QElapsedTimer recInitClock;
  recInitClock.start();
  std::vector<uint8_t> recBytes;
  if (!readAndVerifyModelBytes(dirFd, modelNames.recName, options_.maxModelBytes,
                               options_.requirePinnedManifest ? &options_.expectedRec : nullptr, recBytes, cancel)) {
   return rec;
  }
  if (isCancelled(cancel)) return rec;
  if (options_.testHooks && options_.testHooks->onRecPreloadBeforeSession) {
   options_.testHooks->onRecPreloadBeforeSession(cancel);
   if (isCancelled(cancel)) return rec;
  }
  const qint64 recFileBytes = qint64(recBytes.size());
  rec.useSharedSession = workerCount > 1 &&
                         options_.sharedRecMaxModelBytes > 0 &&
                         recFileBytes > 0 &&
                         recFileBytes <= options_.sharedRecMaxModelBytes;

  // SHARED_SESSION mode (compact pure-CNN recognizers like PP-OCRv6_tiny_rec):
  // 1 shared OrtSession with intra_op=1, DisableMemPattern, CPU arena enabled,
  // use_env_allocators=0, invoked concurrently by up to 6 worker threads.
  // Large SVTR models fall back to 1xN intra-op with MemPattern + env arena.
  const int recIntraThreads = rec.useSharedSession ? 1 : workerCount;
  rec.recSession = createOrtSessionFromBytes(api, warm->ortCtx.env.get(), recBytes, modelNames.recIsOrt,
                                             recIntraThreads,
                                             !rec.useSharedSession && warm->ortCtx.useEnvAllocator,
                                             /*enableMemPattern=*/!rec.useSharedSession,
                                             /*allowSpinning=*/!rec.useSharedSession);
  rec.initMs = recInitClock.elapsed();
  if (isCancelled(cancel) || !rec.recSession) {
   rec.recSession.reset();
   return rec;
  }
  if (!sessionIoNames(api, rec.recSession.get(), rec.recInName, rec.recOutName) ||
      !validateNchwInput(api, rec.recSession.get(), recH, /*requireDynamicWidth=*/true) ||
      !validateRecOutputMeta(api, rec.recSession.get(), vocab)) {
   rec.recSession.reset();
   return rec;
  }
  rec.ok = true;
  return rec;
 };

 RecPrepared recPrep;
 std::atomic<bool> cancelRecPreload{false};
 std::thread recPreloadThread;
 struct RecJoiner {
  std::thread& t;
  std::atomic<bool>& cancel;
  ~RecJoiner() {
   cancel.store(true, std::memory_order_release);
   if (t.joinable()) t.join();
  }
 } recJoiner{recPreloadThread, cancelRecPreload};

 // Preload recSession on a background thread during det execution when the
 // recognizer fits within the compact working-set cap (applied consistently
 // regardless of tile count, Sol Round 1 #8).
 bool shouldPreloadRec = options_.preloadRec &&
                         options_.sharedRecMaxModelBytes > 0 &&
                         !budgetExpired(jobOpts.budgetMs, input.startedAt);
 if (shouldPreloadRec) {
  if (options_.requirePinnedManifest) {
   shouldPreloadRec = options_.expectedRec.bytes > 0 &&
                      options_.expectedRec.bytes <= options_.sharedRecMaxModelBytes;
  } else {
   struct stat rst{};
   const QByteArray recEnc = QFile::encodeName(modelNames.recName);
   shouldPreloadRec = ::fstatat(dirFd, recEnc.constData(), &rst, AT_SYMLINK_NOFOLLOW) == 0 &&
                      S_ISREG(rst.st_mode) && rst.st_size > 0 &&
                      qint64(rst.st_size) <= options_.sharedRecMaxModelBytes;
  }
 }
 bool recPreloadStarted = false;
 if (shouldPreloadRec) {
  try {
   recPreloadThread = std::thread([&] {
    try {
     recPrep = prepareRecSession(&cancelRecPreload);
    } catch (...) {
     recPrep = RecPrepared{};
    }
   });
   recPreloadStarted = true;
  } catch (const std::system_error&) {
   recPreloadStarted = false;
  }
 }

 const int maxBoxes = std::max(1, options_.detMaxBoxes);
 const int rawCap = tiles.size() > 1 ? (maxBoxes <= std::numeric_limits<int>::max() / 2 ? maxBoxes * 2 : maxBoxes) : maxBoxes;
 auto capBoxesByScore = [&](QList<PaddleBox>& list, int limit) {
  if (list.size() <= limit) return;
  std::stable_sort(list.begin(), list.end(), [](const PaddleBox& a, const PaddleBox& b) { return a.score > b.score; });
  list.resize(limit);
  out.truncated = true;
 };

 // 4. Detection of the tiles FROM to TO, added to rawBoxes. False after an error.
 QList<PaddleBox> rawBoxes;
 double maxDetScale = 0.0;
 const auto detect = [&](int from, int to) -> bool {
  const std::array<float, 3> detScaleBgr{1.0f / (255.0f * 0.229f), 1.0f / (255.0f * 0.224f), 1.0f / (255.0f * 0.225f)};
  const std::array<float, 3> detBiasBgr{-0.485f / 0.229f, -0.456f / 0.224f, -0.406f / 0.225f};
  std::vector<float> detInput;

  for (int ti = from; ti < to; ++ti) {
   if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
    out.truncated = true;
    break;
   }
   const auto& tile = tiles[ti];
   const QSize resized = paddle::dbNetInputSize(tile.rect.width(), tile.rect.height());
   if (resized.isEmpty()) continue;
   maxDetScale = std::max(maxDetScale, double(resized.width()) / double(tile.rect.width()));

   resizeBilinearToNchw(image, jobOpts.colour, tile.rect, resized.width(), resized.height(), resized.width(), detScaleBgr, detBiasBgr, 0.0f, maskedCodes, detInput, releaseColourPages);

   const std::array<int64_t, 4> inShape{1, 3, int64_t(resized.height()), int64_t(resized.width())};
   OrtValue* rawInVal = nullptr;
   if (!checkStatus(api, api->CreateTensorWithDataAsOrtValue(warm->ortCtx.memInfo.get(), detInput.data(), detInput.size() * sizeof(float),
                                                            inShape.data(), inShape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &rawInVal)) ||
       !rawInVal) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   ValuePtr inVal(api, rawInVal);

   RunOptionsPtr runOpts;
   {
    OrtRunOptions* rawRun = nullptr;
    if ((options_.testHooks && options_.testHooks->failRunOptionsCreate) ||
        !checkStatus(api, api->CreateRunOptions(&rawRun)) || !rawRun) {
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }
    runOpts.reset(api, rawRun);
    if (warm->ortCtx.useEnvAllocator && ti + 1 == to) {
     (void)checkStatus(api, api->AddRunConfigEntry(runOpts.get(), "memory.enable_memory_arena_shrinkage", "cpu:0"));
    }
   }

   const char* inNames[] = {warm->detInName.c_str()};
   const char* outNames[] = {warm->detOutName.c_str()};
   const OrtValue* inVals[] = {inVal.get()};
   OrtValue* rawOutVal = nullptr;
   std::atomic<bool> detTimedOut{false};
   bool detRunOk = false;
   {
    std::vector<OrtRunOptions*> targets{runOpts.get()};
    const std::function<void(bool)>* onDetFired =
        (options_.testHooks && options_.testHooks->onDetRunTerminated)
            ? &options_.testHooks->onDetRunTerminated
            : nullptr;
    DeadlineWatchdog detWatch(api, std::move(targets), jobOpts.budgetMs, input.startedAt, &detTimedOut, nullptr, onDetFired);
    if (jobOpts.budgetMs > 0 && !detWatch.armed()) {
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }
    if (options_.testHooks && options_.testHooks->onBeforeDetRun) {
     options_.testHooks->onBeforeDetRun(&detTimedOut);
    }
    detRunOk = checkStatus(api, api->Run(warm->detSession.get(), runOpts.get(), inNames, inVals, 1, outNames, 1, &rawOutVal)) && rawOutVal;
    if (options_.testHooks && options_.testHooks->onDetRunResult) {
     options_.testHooks->onDetRunResult(detRunOk);
    }
   }
   if (!detRunOk) {
    if (detTimedOut.load(std::memory_order_acquire) || budgetExpired(jobOpts.budgetMs, input.startedAt)) {
     out.truncated = true;
     break;
    }
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   ValuePtr outVal(api, rawOutVal);

   OrtTensorTypeAndShapeInfo* rawOutInfo = nullptr;
   if (!checkStatus(api, api->GetTensorTypeAndShape(outVal.get(), &rawOutInfo)) || !rawOutInfo) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   TensorInfoPtr outInfo(api, rawOutInfo);

   ONNXTensorElementDataType outType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
   size_t outRank = 0;
   if (!checkStatus(api, api->GetTensorElementType(outInfo.get(), &outType)) || outType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
       !checkStatus(api, api->GetDimensionsCount(outInfo.get(), &outRank)) || (outRank != 4 && outRank != 3)) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   std::vector<int64_t> outDims(outRank, 0);
   if (!checkStatus(api, api->GetDimensions(outInfo.get(), outDims.data(), outDims.size()))) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   const int64_t batch = outDims[0];
   const int64_t channels = outRank == 4 ? outDims[1] : 1;
   const int64_t outH = outRank == 4 ? outDims[2] : outDims[1];
   const int64_t outW = outRank == 4 ? outDims[3] : outDims[2];
   const int64_t maxOutH = std::max<int64_t>(int64_t(resized.height()) * 2, 64);
   const int64_t maxOutW = std::max<int64_t>(int64_t(resized.width()) * 2, 64);
   if (batch != 1 || channels != 1 || outH <= 0 || outW <= 0 ||
       outH > maxOutH || outW > maxOutW ||
       outH > kMaxDetMapElements / outW) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }

   float* probPtr = nullptr;
   if (!checkStatus(api, api->GetTensorMutableData(outVal.get(), reinterpret_cast<void**>(&probPtr))) || !probPtr) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }

   QList<PaddleBox> tileBoxes = paddle::extractDbNetBoxes(probPtr, int(outW), int(outH), tile, options_, &out.truncated, rawCap);
   rawBoxes.append(tileBoxes);
   if (tiles.size() > 1 && rawBoxes.size() > rawCap) {
    rawBoxes = paddle::deduplicateTileBoxesBounded(std::move(rawBoxes), jobOpts.budgetMs, input.startedAt, &out.truncated);
    capBoxesByScore(rawBoxes, rawCap);
   }
  }
  return true;
 };

 // 5. Join the preloaded recSession (or create it synchronously). False after an error or when the time is up.
 // Actively signal cancelRecPreload if the recognition budget expires BEFORE
 // or DURING the join/init (Sol Round 1 #2, Round 2 #1).
 qint64 recWaitMs = 0;
 const auto startReader = [&]() -> bool {
  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   cancelRecPreload.store(true, std::memory_order_release);
   if (recPreloadThread.joinable()) recPreloadThread.join();
   out.truncated = true;
   return false;
  }
  if (recPreloadStarted) {
   QElapsedTimer waitClock;
   waitClock.start();
   {
    DeadlineWatchdog recJoinWatch(nullptr, {}, jobOpts.budgetMs, input.startedAt, nullptr, &cancelRecPreload);
    if (jobOpts.budgetMs > 0 && !recJoinWatch.armed()) {
     cancelRecPreload.store(true, std::memory_order_release);
     if (recPreloadThread.joinable()) recPreloadThread.join();
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }
    if (options_.testHooks && options_.testHooks->onRecJoinWatchdogArmed) {
     options_.testHooks->onRecJoinWatchdogArmed(recJoinWatch.asyncArmed(),
                                                cancelRecPreload.load(std::memory_order_acquire));
    }
    if (recPreloadThread.joinable()) recPreloadThread.join();
   }
   recWaitMs = waitClock.elapsed();
  } else {
   std::atomic<bool> syncRecCancel{false};
   DeadlineWatchdog syncRecWatch(nullptr, {}, jobOpts.budgetMs, input.startedAt, nullptr, &syncRecCancel);
   if (jobOpts.budgetMs > 0 && !syncRecWatch.armed()) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   recPrep = prepareRecSession(&syncRecCancel);
   recWaitMs = recPrep.initMs;
  }
  out.engineStartMs = detStartMs + recWaitMs;

  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   out.truncated = true;
   return false;
  }

  if (!recPrep.ok || !recPrep.recSession) {
   out.error = QStringLiteral("engine_unavailable");
   return false;
  }
  return true;
 };

 const int recMinW = std::max(8, options_.recMinWidth);
 const int recMaxW = std::max(recMinW, options_.recMaxWidth);

 // Flatten all crops (including ultra-wide line chunks) into independent tasks
 // so several workers can take them in reading order while final
 // stitching and line assembly remain 100% deterministic in reading order.
 struct RecChunkTask {
  int boxIndex = 0;
  int chunkIndex = 0;
  QRect cropRect;
  double cropOffsetX = 0.0;
  double stitchX = 0.0;
  int contentW = 0;
  int inputW = 0;
  int drawW = 0;
 };
 struct BoxSlot {
  QRect cropRect;
  QRect lineRect;
  size_t firstTask = 0;
  size_t taskCount = 0;
 };

 std::vector<BoxSlot> boxSlots;
 std::vector<RecChunkTask> tasks;
 std::vector<QList<PaddleSpanToken>> taskSpans;
 std::vector<uint8_t> taskDone;

 // Read BOXES, whose lines were found as DETECTED, after those read before. False after an error.
 const auto read = [&](const QList<PaddleBox>& boxes, const QList<PaddleBox>& detected) -> bool {
  const size_t firstTask = tasks.size();
  for (int bi = 0; bi < boxes.size(); ++bi) {
   const QRect cropRect = boxes[bi].rect.intersected(QRect(0, 0, image.width, image.height));
   if (cropRect.isEmpty()) continue;

   BoxSlot slot;
   slot.cropRect = cropRect;
   slot.lineRect = detected[bi].rect.intersected(cropRect);
   slot.firstTask = tasks.size();

   const int targetW = std::max(1, int(std::ceil(double(cropRect.width()) * double(recH) / double(cropRect.height()))));
   if (targetW <= recMaxW) {
    const int inputW = std::max(recMinW, std::min(targetW, recMaxW));
    const int drawW = std::min(targetW, inputW);
    tasks.push_back({int(boxSlots.size()), 0, cropRect, 0.0, 0.0, targetW, inputW, drawW});
   } else {
    const int chunkSrcW = std::max(cropRect.height(), int(std::floor(double(recMaxW) * double(cropRect.height()) / double(recH))));
    const int overlapSrcW = std::clamp(2 * cropRect.height(), 16, std::max(16, chunkSrcW / 4));
    int x = 0;
    int prevChunkEnd = 0;
    int chunkIdx = 0;
    while (x < cropRect.width()) {
     const int xEnd = std::min(cropRect.width(), x + chunkSrcW);
     const QRect chunkRect(cropRect.x() + x, cropRect.y(), xEnd - x, cropRect.height());
     const int contentW = std::max(1, int(std::ceil(double(chunkRect.width()) * double(recH) / double(chunkRect.height()))));
     const int inputW = std::max(recMinW, std::min(contentW, recMaxW));
     const int drawW = std::min(contentW, inputW);
     const double stitchX = chunkIdx > 0 ? 0.5 * (double(x) + double(prevChunkEnd)) : 0.0;
     tasks.push_back({int(boxSlots.size()), chunkIdx, chunkRect, double(x), stitchX, contentW, inputW, drawW});
     prevChunkEnd = xEnd;
     ++chunkIdx;
     if (xEnd >= cropRect.width()) break;
     x = std::max(x + 1, xEnd - overlapSrcW);
    }
   }
   slot.taskCount = tasks.size() - slot.firstTask;
   boxSlots.push_back(slot);
  }

  const std::array<float, 3> recScaleBgr{1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
  const std::array<float, 3> recBiasBgr{-1.0f, -1.0f, -1.0f};

  taskSpans.resize(tasks.size());
  taskDone.resize(tasks.size(), 0);
  const size_t taskCount = tasks.size() - firstTask;
  const int numWorkers = (recPrep.useSharedSession && taskCount > 1)
                             ? std::min<int>(workerCount, int(taskCount))
                             : 1;
  const bool releaseInRec = releaseColourPages && numWorkers == 1;

  auto runRecTask = [&](const RecChunkTask& task,
                        std::vector<float>& recInput,
                        OrtRunOptions* runOpts,
                        QList<PaddleSpanToken>& spansOut,
                        bool& runFailed,
                        bool& modelError) {
   runFailed = false;
   modelError = false;
   spansOut.clear();
   if (task.cropRect.isEmpty()) return;

   resizeBilinearToNchw(image, jobOpts.colour, task.cropRect, task.drawW, recH, task.inputW,
                        recScaleBgr, recBiasBgr, 0.0f, maskedCodes, recInput, releaseInRec);

   const std::array<int64_t, 4> inShape{1, 3, int64_t(recH), int64_t(task.inputW)};
   OrtValue* rawInVal = nullptr;
   if (!checkStatus(api, api->CreateTensorWithDataAsOrtValue(warm->ortCtx.memInfo.get(), recInput.data(), recInput.size() * sizeof(float),
                                                            inShape.data(), inShape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &rawInVal)) ||
       !rawInVal) {
    modelError = true;
    return;
   }
   ValuePtr inVal(api, rawInVal);

   const char* inNames[] = {recPrep.recInName.c_str()};
   const char* outNames[] = {recPrep.recOutName.c_str()};
   const OrtValue* inVals[] = {inVal.get()};
   OrtValue* rawOutVal = nullptr;
   if (!checkStatus(api, api->Run(recPrep.recSession.get(), runOpts, inNames, inVals, 1, outNames, 1, &rawOutVal)) || !rawOutVal) {
    runFailed = true;
    return;
   }
   ValuePtr outVal(api, rawOutVal);

   OrtTensorTypeAndShapeInfo* rawOutInfo = nullptr;
   if (!checkStatus(api, api->GetTensorTypeAndShape(outVal.get(), &rawOutInfo)) || !rawOutInfo) {
    modelError = true;
    return;
   }
   TensorInfoPtr outInfo(api, rawOutInfo);

   ONNXTensorElementDataType outType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
   size_t outRank = 0;
   if (!checkStatus(api, api->GetTensorElementType(outInfo.get(), &outType)) || outType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
       !checkStatus(api, api->GetDimensionsCount(outInfo.get(), &outRank)) || outRank != 3) {
    modelError = true;
    return;
   }
   std::array<int64_t, 3> outDims{};
   if (!checkStatus(api, api->GetDimensions(outInfo.get(), outDims.data(), outDims.size()))) {
    modelError = true;
    return;
   }
   const int64_t timesteps = outDims[1];
   const int64_t numClasses = outDims[2];
   if (outDims[0] != 1 || timesteps <= 0 || numClasses <= 1 ||
       timesteps > std::numeric_limits<int>::max() || numClasses > std::numeric_limits<int>::max() ||
       timesteps > kMaxTensorElements / numClasses ||
       !validRecClassCount(numClasses, vocab)) {
    modelError = true;
    return;
   }
   float* outPtr = nullptr;
   if (!checkStatus(api, api->GetTensorMutableData(outVal.get(), reinterpret_cast<void**>(&outPtr))) || !outPtr) {
    modelError = true;
    return;
   }

   const auto tokens = paddle::decodeCtcGreedy(outPtr, int(timesteps), int(numClasses), vocab);
   spansOut = paddle::tokensToCropSpans(tokens, int(timesteps), task.inputW, task.drawW, task.cropRect.width(), task.cropOffsetX);
  };

  bool anyModelError = false;
  if (numWorkers > 1) {
   // Allocate one dedicated OrtRunOptions per worker slot before spawning threads
   // so any worker hitting the budget deadline (or DeadlineWatchdog) can terminate
   // sibling Run() calls. Fail closed if CreateRunOptions fails (Sol Round 2 #5).
   std::vector<RunOptionsPtr> workerRunOpts(static_cast<size_t>(numWorkers));
   for (int w = 0; w < numWorkers; ++w) {
    OrtRunOptions* rawRun = nullptr;
    if ((options_.testHooks && options_.testHooks->failRunOptionsCreate) ||
        !checkStatus(api, api->CreateRunOptions(&rawRun)) || !rawRun) {
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }
    workerRunOpts[size_t(w)].reset(api, rawRun);
   }

   std::atomic<size_t> nextOrder{0};
   std::atomic<bool> stopFlag{false};
   std::atomic<bool> truncatedFlag{false};
   std::atomic<bool> modelErrorFlag{false};

   const auto terminateAllRuns = [&] {
    for (int w = 0; w < numWorkers; ++w) {
     if (workerRunOpts[size_t(w)]) {
      (void)checkStatus(api, api->RunOptionsSetTerminate(workerRunOpts[size_t(w)].get()));
     }
    }
   };

   const auto workerLoop = [&](int workerId) {
    try {
     std::vector<float> recInput;
     OrtRunOptions* runOpts = workerRunOpts[size_t(workerId)].get();
     while (!stopFlag.load(std::memory_order_acquire)) {
      if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
       truncatedFlag.store(true, std::memory_order_release);
       stopFlag.store(true, std::memory_order_release);
       terminateAllRuns();
       break;
      }
      const size_t pos = nextOrder.fetch_add(1, std::memory_order_relaxed);
      if (pos >= taskCount) break;
      const size_t taskIdx = firstTask + pos; // in reading order: a cut leaves no holes in the text
      bool runFailed = false;
      bool err = false;
      runRecTask(tasks[taskIdx], recInput, runOpts, taskSpans[taskIdx], runFailed, err);
      if (err) {
       // Tensor/shape/class-count validation errors always fail closed regardless of deadline.
       modelErrorFlag.store(true, std::memory_order_release);
       stopFlag.store(true, std::memory_order_release);
       terminateAllRuns();
       break;
      }
      if (runFailed) {
       if (truncatedFlag.load(std::memory_order_acquire) || budgetExpired(jobOpts.budgetMs, input.startedAt)) {
        truncatedFlag.store(true, std::memory_order_release);
        stopFlag.store(true, std::memory_order_release);
        terminateAllRuns();
       } else {
        modelErrorFlag.store(true, std::memory_order_release);
        stopFlag.store(true, std::memory_order_release);
        terminateAllRuns();
       }
       break;
      }
      taskDone[taskIdx] = 1;
     }
    } catch (...) {
     modelErrorFlag.store(true, std::memory_order_release);
     stopFlag.store(true, std::memory_order_release);
     terminateAllRuns();
    }
   };

   {
    // Active deadline observer strictly scoped inside workerRunOpts + recSession
    // lifetimes so in-flight OrtApi::Run() calls are terminated on expiry even
    // when no worker is between tasks (Sol Round 1 #3).
    std::vector<OrtRunOptions*> watchTargets;
    watchTargets.reserve(static_cast<size_t>(numWorkers));
    for (int w = 0; w < numWorkers; ++w) {
     watchTargets.push_back(workerRunOpts[size_t(w)].get());
    }
    DeadlineWatchdog recWatch(api, std::move(watchTargets), jobOpts.budgetMs, input.startedAt, &truncatedFlag, &stopFlag);
    if (jobOpts.budgetMs > 0 && !recWatch.armed()) {
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }

    std::vector<std::thread> workers;
    workers.reserve(size_t(numWorkers - 1));
    struct WorkerJoiner {
     std::vector<std::thread>& list;
     ~WorkerJoiner() {
      for (auto& t : list) {
       if (t.joinable()) t.join();
      }
     }
    } joinWorkers{workers};

    for (int w = 1; w < numWorkers; ++w) {
     try {
      workers.emplace_back(workerLoop, w);
     } catch (const std::system_error&) {
      break;
     }
    }
    workerLoop(0);
    for (auto& t : workers) {
     if (t.joinable()) t.join();
    }
    workers.clear();
   }

   if (truncatedFlag.load(std::memory_order_acquire)) out.truncated = true;
   anyModelError = modelErrorFlag.load(std::memory_order_acquire);
  } else {
   std::vector<float> recInput;
   RunOptionsPtr runOpts;
   {
    OrtRunOptions* rawRun = nullptr;
    if ((options_.testHooks && options_.testHooks->failRunOptionsCreate) ||
        !checkStatus(api, api->CreateRunOptions(&rawRun)) || !rawRun) {
     out.error = QStringLiteral("engine_unavailable");
     return false;
    }
    runOpts.reset(api, rawRun);
   }
   std::atomic<bool> singleTimedOut{false};
   std::vector<OrtRunOptions*> singleTargets{runOpts.get()};
   DeadlineWatchdog singleWatch(api, std::move(singleTargets), jobOpts.budgetMs, input.startedAt, &singleTimedOut);
   if (jobOpts.budgetMs > 0 && !singleWatch.armed()) {
    out.error = QStringLiteral("engine_unavailable");
    return false;
   }
   for (size_t i = firstTask; i < tasks.size(); ++i) {
    if (singleTimedOut.load(std::memory_order_acquire) || budgetExpired(jobOpts.budgetMs, input.startedAt)) {
     out.truncated = true;
     break;
    }
    bool runFailed = false;
    bool err = false;
    runRecTask(tasks[i], recInput, runOpts.get(), taskSpans[i], runFailed, err);
    if (err) {
     anyModelError = true;
     break;
    }
    if (runFailed) {
     if (singleTimedOut.load(std::memory_order_acquire) || budgetExpired(jobOpts.budgetMs, input.startedAt)) {
      out.truncated = true;
     } else {
      anyModelError = true;
     }
     break;
    }
    taskDone[i] = 1;
   }
  }
  if (anyModelError) {
   out.error = QStringLiteral("engine_unavailable");
   return false;
  }
  return true;
 };

 const bool byRows = qint64(image.width) * image.height >= options_.byRowsPixels;
 // Finding and reading take turns with the memory. What one freed goes back to the system before the other starts:
 // the C library keeps it otherwise, and a page of 24 megapixels peaked 30 MiB higher than in a single pass.
 const auto giveMemoryBack = [&] {
#ifdef __GLIBC__
  if (byRows) ::malloc_trim(0);
#endif
 };

 QElapsedTimer runClock;
 runClock.start();
 int boxesRead = 0;
 bool readerStarted = false;
 // A line that reaches the next row of tiles waits for it.
 for (int from = 0, to = 0; from < tiles.size(); from = to) {
  to = from + 1;
  while (to < tiles.size() && (!byRows || tiles[to].rect.top() == tiles[from].rect.top())) ++to;
  const bool last = to == tiles.size();
  if (!detect(from, to)) return out;
  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   out.truncated = true;
   break;
  }
  // Free det's weights and activation memory as soon as nothing needs them
  // (keeping the shared warm->ortCtx alive for recSession).
  if (last) warm->detSession.reset();
  giveMemoryBack();

  QList<PaddleBox> boxes = tiles.size() > 1
                               ? paddle::deduplicateTileBoxesBounded(std::move(rawBoxes), jobOpts.budgetMs, input.startedAt, &out.truncated)
                               : std::move(rawBoxes);
  const int ready = paddle::sortReadingOrder(boxes, last ? image.height : tiles[to].rect.top());
  rawBoxes = boxes.sliced(ready);
  boxes.resize(ready);
  paddle::joinLinePieces(boxes);
  const bool full = boxes.size() > maxBoxes - boxesRead;
  if (full) {
   boxes.resize(maxBoxes - boxesRead);
   out.truncated = true;
  }
  boxesRead += int(boxes.size());
  if (boxes.isEmpty() && !last && !full) continue;
  if (!readerStarted && !startReader()) {
   if (!out.error.isEmpty()) return out;
   break;
  }
  readerStarted = true;
  if (boxes.isEmpty()) break;
  // Lines are put together from the boxes as detected: widened ones would close the gap between two columns.
  const QList<PaddleBox> detected = boxes;
  boxes += rawBoxes;
  paddle::widenBoxes(boxes, image.width, options_.detWiden);
  boxes.resize(detected.size());
  if (!read(boxes, detected)) return out;
  if (full) break;
  giveMemoryBack();
 }
 out.recognition.scale = maxDetScale > 0.0 ? std::clamp(maxDetScale, 0.0, 64.0) : 1.0;
 out.engineStartMs = detStartMs + recWaitMs;

 if (tasks.empty()) {
  if (budgetExpired(jobOpts.budgetMs, input.startedAt)) {
   out.truncated = true;
   out.recognitionMs = runClock.elapsed() - recWaitMs;
   return out;
  }
  // Always probe recognizer runtime output shape (batch, timesteps, class count)
  // with a minimal tensor so models with valid static metadata but incompatible
  // runtime output dimensions still fail closed on blank images.
  std::vector<float> probeInput(size_t(3) * size_t(recH) * size_t(recMinW), 0.0f);
  const std::array<int64_t, 4> inShape{1, 3, int64_t(recH), int64_t(recMinW)};
  OrtValue* rawInVal = nullptr;
  if (!checkStatus(api, api->CreateTensorWithDataAsOrtValue(warm->ortCtx.memInfo.get(), probeInput.data(), probeInput.size() * sizeof(float),
                                                           inShape.data(), inShape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &rawInVal)) ||
      !rawInVal) {
   out.error = QStringLiteral("engine_unavailable");
   return out;
  }
  ValuePtr inVal(api, rawInVal);
  RunOptionsPtr probeRunOpts;
  {
   OrtRunOptions* rawRun = nullptr;
   if ((options_.testHooks && options_.testHooks->failRunOptionsCreate) ||
       !checkStatus(api, api->CreateRunOptions(&rawRun)) || !rawRun) {
    out.error = QStringLiteral("engine_unavailable");
    return out;
   }
   probeRunOpts.reset(api, rawRun);
  }
  const char* inNames[] = {recPrep.recInName.c_str()};
  const char* outNames[] = {recPrep.recOutName.c_str()};
  const OrtValue* inVals[] = {inVal.get()};
  OrtValue* rawOutVal = nullptr;
  std::atomic<bool> probeTimedOut{false};
  bool probeOk = false;
  {
   std::vector<OrtRunOptions*> targets{probeRunOpts.get()};
   DeadlineWatchdog probeWatch(api, std::move(targets), jobOpts.budgetMs, input.startedAt, &probeTimedOut);
   if (jobOpts.budgetMs > 0 && !probeWatch.armed()) {
    out.error = QStringLiteral("engine_unavailable");
    return out;
   }
   probeOk = checkStatus(api, api->Run(recPrep.recSession.get(), probeRunOpts.get(), inNames, inVals, 1, outNames, 1, &rawOutVal)) && rawOutVal;
  }
  if (!probeOk) {
   if (probeTimedOut.load(std::memory_order_acquire) || budgetExpired(jobOpts.budgetMs, input.startedAt)) {
    out.truncated = true;
    out.recognitionMs = runClock.elapsed() - recWaitMs;
    return out;
   }
   out.error = QStringLiteral("engine_unavailable");
   return out;
  }
  ValuePtr outVal(api, rawOutVal);
  OrtTensorTypeAndShapeInfo* rawOutInfo = nullptr;
  if (!checkStatus(api, api->GetTensorTypeAndShape(outVal.get(), &rawOutInfo)) || !rawOutInfo) {
   out.error = QStringLiteral("engine_unavailable");
   return out;
  }
  TensorInfoPtr outInfo(api, rawOutInfo);
  ONNXTensorElementDataType outType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
  size_t outRank = 0;
  std::array<int64_t, 3> outDims{};
  if (!checkStatus(api, api->GetTensorElementType(outInfo.get(), &outType)) || outType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
      !checkStatus(api, api->GetDimensionsCount(outInfo.get(), &outRank)) || outRank != 3 ||
      !checkStatus(api, api->GetDimensions(outInfo.get(), outDims.data(), outDims.size())) ||
      outDims[0] != 1 || outDims[1] <= 0 || outDims[2] <= 1 ||
      outDims[1] > std::numeric_limits<int>::max() || outDims[2] > std::numeric_limits<int>::max() ||
      outDims[1] > kMaxTensorElements / outDims[2] ||
      !validRecClassCount(outDims[2], vocab)) {
   out.error = QStringLiteral("engine_unavailable");
   return out;
  }
  out.recognitionMs = runClock.elapsed() - recWaitMs;
  return out;
 }

 // 6. Deterministically stitch chunks and group horizontally adjacent boxes on
 //    the same visual row into shared Line objects in reading order.
 int currentLineIdx = -1;
 int currentBlock = 0;
 QRect currentLineRect;

 // The crops are read in order, so everything after the first one that wasn't read is missing or a stray piece.
 const size_t done = size_t(std::find(taskDone.begin(), taskDone.end(), uint8_t(0)) - taskDone.begin());
 for (const auto& slot : boxSlots) {
  QList<PaddleSpanToken> lineSpans;
  bool anyChunkDone = false;
  for (size_t k = 0; k < slot.taskCount; ++k) {
   const size_t ti = slot.firstTask + k;
   if (ti >= done) {
    out.truncated = true;
    break;
   }
   if (!anyChunkDone) {
    lineSpans = std::move(taskSpans[ti]);
   } else {
    const double stitchX = tasks[ti].stitchX;
    while (!lineSpans.isEmpty() && 0.5 * (lineSpans.last().x0 + lineSpans.last().x1) >= stitchX) {
     lineSpans.removeLast();
    }
    for (auto& sp : taskSpans[ti]) {
     if (0.5 * (sp.x0 + sp.x1) >= stitchX) {
      lineSpans.append(std::move(sp));
     }
    }
   }
   anyChunkDone = true;
  }
  if (!anyChunkDone) continue;

  const QRect& lineRect = slot.lineRect;
  bool sameVisualLine = false;
  if (currentLineIdx >= 0) {
   const int overlapY = std::min(currentLineRect.bottom(), lineRect.bottom()) - std::max(currentLineRect.top(), lineRect.top()) + 1;
   const int minH = std::max(1, std::min(currentLineRect.height(), lineRect.height()));
   const int horizGap = lineRect.left() - (currentLineRect.right() + 1);
   const int maxSameLineGap = 3 * std::max(currentLineRect.height(), lineRect.height());
   if (overlapY * 2 >= minH && horizGap >= -minH / 2 && horizGap <= maxSameLineGap) {
    sameVisualLine = true;
   }
  }

  const int tentativeLineIdx = sameVisualLine ? currentLineIdx : int(out.recognition.lines.size());
  // Retain every non-empty recognized word (minConfidence = 0.0f) so unfiltered
  // Quick redact candidates receive low-confidence words; copied text filters
  // them separately via out.minCopyConfidence.
  QList<Word> lineWords = paddle::sliceSpanWords(lineSpans, slot.cropRect, imageSize, tentativeLineIdx, 0.0f);
  if (lineWords.isEmpty()) continue;

  if (!sameVisualLine) {
   if (currentLineIdx >= 0) {
    const int vertGap = lineRect.top() - (currentLineRect.bottom() + 1);
    const int refH = std::max(1, std::max(currentLineRect.height(), lineRect.height()));
    if (vertGap > (refH * 6) / 5) {
     ++currentBlock;
    }
   }
   currentLineIdx = int(out.recognition.lines.size());
   currentLineRect = lineRect;
   out.recognition.lines.append(Line{lineRect, currentBlock, 0, false});
  } else {
   currentLineRect = currentLineRect.united(lineRect);
   out.recognition.lines[currentLineIdx].rect = currentLineRect;
  }

  for (auto& w : lineWords) {
   w.line = currentLineIdx;
   w.lineHeight = currentLineRect.height();
   out.recognition.words.append(std::move(w));
  }
 }

 out.recognitionMs = runClock.elapsed() - recWaitMs;
 return out;
}

} // namespace putgd::ocr
