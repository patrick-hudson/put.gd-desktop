#include "platform/gnome/GnomeProtocol.h"
#include "core/SanitizedPng.h"
#include <QTest>
#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <array>

using namespace putgd;

class GnomeBridgeTest final : public QObject {
  Q_OBJECT
  QJsonObject meta(const QByteArray& bytes, const QString& mime = "text/plain;charset=utf-8") {
    return {{"version", 1}, {"requestId", "synthetic-request"}, {"mime", mime}, {"bytes", bytes.size()}};
  }

 private slots:
  void forgedStaleAndLengthMismatchAreRejected() {
    const QByteArray bytes = "synthetic";
    QCOMPARE(gnome::decodeTransfer(meta(bytes), bytes, "another-request", {}).error.code, QString("bridge_protocol"));
    auto metadata = meta(bytes);
    metadata["bytes"] = bytes.size() + 1;
    QCOMPARE(gnome::decodeTransfer(metadata, bytes, "synthetic-request", {}).error.code, QString("bridge_protocol"));
    metadata = meta(bytes);
    metadata["version"] = 2;
    QCOMPARE(gnome::decodeTransfer(metadata, bytes, "synthetic-request", {}).error.code, QString("bridge_protocol"));
  }

  void boundedTextAndImageBeforeDecode() {
    ResourceLimits limits;
    limits.clipboardTextBytes = 4;
    const QByteArray text = "oversized";
    QCOMPARE(gnome::decodeTransfer(meta(text), text, "synthetic-request", limits).error.code, QString("input_excessive"));
    QImage image(16, 8, QImage::Format_ARGB32);
    image.fill(Qt::green);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(image.save(&buffer, "PNG"));
    limits.imagePixels = 100;
    QCOMPARE(gnome::decodeTransfer(meta(png, "image/png"), png, "synthetic-request", limits).error.code, QString("input_excessive"));
    limits.imagePixels = 200;
    auto result = gnome::decodeTransfer(meta(png, "image/png"), png, "synthetic-request", limits);
    QVERIFY(!result.error);
    QCOMPARE(result.payload.image.size(), image.size());
    QCOMPARE(result.payload.image.pixelColor(4, 3), QColor(Qt::green));
  }

  void captureFramesComposeGapsAndRejectMalformedGeometry() {
    QImage image(8, 4, QImage::Format_ARGB32);
    image.fill(Qt::red);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(image.save(&buffer, "PNG"));
    const QByteArray bytes = png + png;
    QJsonArray frames;
    frames.append(QJsonObject{{"offset", 0}, {"length", png.size()}, {"identity", "left"}, {"logical", QJsonArray{-4, 0, 4, 2}}, {"native", QJsonArray{0, 0, 8, 4}}, {"density", 2}, {"rotation", 0}});
    frames.append(QJsonObject{{"offset", png.size()}, {"length", png.size()}, {"identity", "right"}, {"logical", QJsonArray{2, 0, 4, 2}}, {"native", QJsonArray{0, 0, 8, 4}}, {"density", 2}, {"rotation", 0}});
    auto metadata = meta(bytes, "application/x-putgd-capture");
    metadata["frames"] = frames;
    metadata["selection"] = QJsonArray{-4, 0, 10, 2};
    auto result = gnome::decodeTransfer(metadata, bytes, "synthetic-request", {});
    QVERIFY2(!result.error, qPrintable(result.error.message));
    QCOMPARE(result.payload.image.size(), QSize(20, 4));
    auto frame = frames[0].toObject();
    frame["length"] = bytes.size() + 1;
    frames[0] = frame;
    metadata["frames"] = frames;
    QCOMPARE(gnome::decodeTransfer(metadata, bytes, "synthetic-request", {}).error.code, QString("bridge_protocol"));
  }

  void malformedImageAndUnsupportedMimeAreRejected() {
    const QByteArray bytes = "synthetic invalid image";
    QCOMPARE(gnome::decodeTransfer(meta(bytes, "image/png"), bytes, "synthetic-request", {}).error.code, QString("source_unsupported"));
    QCOMPARE(gnome::decodeTransfer(meta(bytes, "application/octet-stream"), bytes, "synthetic-request", {}).error.code, QString("source_unsupported"));
  }

  void croppedFramesMatchFullMonitorPixelsAcrossScales() {
    auto encode = [](const QImage& img) -> QByteArray {
      QByteArray png;
      QBuffer buffer(&png);
      if (!buffer.open(QIODevice::WriteOnly) || !img.save(&buffer, "PNG"))
        return {};
      return png;
    };
    auto pattern = [](int w, int h) {
      QImage img(w, h, QImage::Format_ARGB32);
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          img.setPixelColor(x, y, QColor((x * 17 + y * 3) & 255, (y * 29 + x) & 255, (x ^ y) & 255, 255));
      return img;
    };
    // 125% (160x120 logical -> 200x150 physical, step 4 logical = 5 physical)
    // plus a second 150% monitor (160x100 logical -> 240x150 physical, step 2 logical = 3 physical).
    const QImage full1 = pattern(200, 150);
    const QImage full2 = pattern(240, 150);
    const QByteArray full1Png = encode(full1), full2Png = encode(full2);
    QVERIFY(!full1Png.isEmpty());
    QVERIFY(!full2Png.isEmpty());

    // Single-monitor odd selection at 125%: [21, 17, 45, 31] -> aligned [20, 16, 48, 32] -> px [25, 20, 60, 40].
    {
      const QJsonArray sel{21, 17, 45, 31};
      auto fullMeta = meta(full1Png, "application/x-putgd-capture");
      fullMeta["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", full1Png.size()}, {"identity", "m1"},
          {"logical", QJsonArray{0, 0, 160, 120}}, {"native", QJsonArray{0, 0, 200, 150}}, {"density", 1.25}, {"rotation", 0}}};
      fullMeta["selection"] = sel;
      const auto expected = gnome::decodeTransfer(fullMeta, full1Png, "synthetic-request", {});
      QVERIFY(!expected.error);

      const QByteArray cropPng = encode(full1.copy(25, 20, 60, 40));
      auto cropMeta = meta(cropPng, "application/x-putgd-capture");
      cropMeta["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", cropPng.size()}, {"identity", "m1"},
          {"logical", QJsonArray{20, 16, 48, 32}}, {"native", QJsonArray{0, 0, 60, 40}}, {"density", 1.25}, {"rotation", 0}}};
      cropMeta["selection"] = sel;
      const auto actual = gnome::decodeTransfer(cropMeta, cropPng, "synthetic-request", {});
      QVERIFY(!actual.error);
      QCOMPARE(actual.payload.image.size(), expected.payload.image.size());
      QCOMPARE(actual.payload.image.convertToFormat(QImage::Format_ARGB32), expected.payload.image.convertToFormat(QImage::Format_ARGB32));
    }

    // Cross-monitor mixed-scale selection spanning 125% m1 [0..160] and 150% m2 [160..320].
    {
      const QJsonArray sel{141, 19, 50, 35};
      const QByteArray fullBytes = full1Png + full2Png;
      auto fullMeta = meta(fullBytes, "application/x-putgd-capture");
      fullMeta["frames"] = QJsonArray{
          QJsonObject{{"offset", 0}, {"length", full1Png.size()}, {"identity", "m1"},
              {"logical", QJsonArray{0, 0, 160, 120}}, {"native", QJsonArray{0, 0, 200, 150}}, {"density", 1.25}, {"rotation", 0}},
          QJsonObject{{"offset", full1Png.size()}, {"length", full2Png.size()}, {"identity", "m2"},
              {"logical", QJsonArray{160, 0, 160, 100}}, {"native", QJsonArray{0, 0, 240, 150}}, {"density", 1.5}, {"rotation", 0}}};
      fullMeta["selection"] = sel;
      const auto expected = gnome::decodeTransfer(fullMeta, fullBytes, "synthetic-request", {});
      QVERIFY(!expected.error);

      // m1 intersection [141, 19, 19, 35] -> aligned [140, 16, 20, 40] -> px [175, 20, 25, 50].
      // m2 intersection [160, 19, 31, 35] -> aligned [160, 18, 32, 36] -> px [0, 27, 48, 54].
      const QByteArray crop1Png = encode(full1.copy(175, 20, 25, 50));
      const QByteArray crop2Png = encode(full2.copy(0, 27, 48, 54));
      const QByteArray cropBytes = crop1Png + crop2Png;
      auto cropMeta = meta(cropBytes, "application/x-putgd-capture");
      cropMeta["frames"] = QJsonArray{
          QJsonObject{{"offset", 0}, {"length", crop1Png.size()}, {"identity", "m1"},
              {"logical", QJsonArray{140, 16, 20, 40}}, {"native", QJsonArray{0, 0, 25, 50}}, {"density", 1.25}, {"rotation", 0}},
          QJsonObject{{"offset", crop1Png.size()}, {"length", crop2Png.size()}, {"identity", "m2"},
              {"logical", QJsonArray{160, 18, 32, 36}}, {"native", QJsonArray{0, 0, 48, 54}}, {"density", 1.5}, {"rotation", 0}}};
      cropMeta["selection"] = sel;
      const auto actual = gnome::decodeTransfer(cropMeta, cropBytes, "synthetic-request", {});
      QVERIFY(!actual.error);
      QCOMPARE(actual.payload.image.size(), expected.payload.image.size());
      QCOMPARE(actual.payload.image.convertToFormat(QImage::Format_ARGB32), expected.payload.image.convertToFormat(QImage::Format_ARGB32));
    }
  }

  void singleFrameCaptureStripsMetadataAndRejectsHiddenTransparentColor() {
    auto be32 = [](quint32 v) {
      QByteArray out(4, '\0');
      out[0] = char((v >> 24) & 0xff);
      out[1] = char((v >> 16) & 0xff);
      out[2] = char((v >> 8) & 0xff);
      out[3] = char(v & 0xff);
      return out;
    };
    auto makeChunk = [&](const QByteArray& type, const QByteArray& data) {
      static const auto table = [] {
        std::array<quint32, 256> t{};
        for (quint32 n = 0; n < 256; ++n) {
          quint32 c = n;
          for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320U ^ (c >> 1) : c >> 1;
          t[n] = c;
        }
        return t;
      }();
      const QByteArray body = type + data;
      quint32 c = 0xffffffffU;
      for (char ch : body) c = table[(c ^ quint8(ch)) & 0xff] ^ (c >> 8);
      return be32(quint32(data.size())) + body + be32(c ^ 0xffffffffU);
    };
    auto insertBeforeIend = [](const QByteArray& png, const QByteArray& extra) {
      return png.left(png.size() - 12) + extra + png.right(12);
    };
    auto encode = [](const QImage& img) -> QByteArray {
      QByteArray png;
      QBuffer buffer(&png);
      if (!buffer.open(QIODevice::WriteOnly) || !img.save(&buffer, "PNG"))
        return {};
      return png;
    };

    // 1. Opaque single-frame capture with Shell-style tEXt + extra metadata chunks:
    //    metadata is stripped cleanly and verified bytes pass straight through.
    QImage rgb(32, 24, QImage::Format_RGB32);
    rgb.fill(QColor(25, 110, 180));
    rgb.setPixelColor(7, 5, QColor(240, 200, 40));
    QByteArray dirty = encode(rgb);
    QVERIFY(!dirty.isEmpty());
    dirty = insertBeforeIend(dirty, makeChunk("tEXt", QByteArray("Software\0gnome-screenshot", 25)));
    dirty = insertBeforeIend(dirty, makeChunk("tEXt", QByteArray("Creation Time\0CANARY-TIME", 25)));
    dirty = insertBeforeIend(dirty, makeChunk("iTXt", QByteArray("Comment\0\0\0\0\0CANARY-ITXT", 23)));
    dirty = insertBeforeIend(dirty, makeChunk("eXIf", QByteArray("CANARY-EXIF")));
    dirty = insertBeforeIend(dirty, makeChunk("tIME", QByteArray(7, '\x01')));
    dirty = insertBeforeIend(dirty, makeChunk("iCCP", QByteArray("CANARY-ICC")));
    dirty = insertBeforeIend(dirty, makeChunk("pHYs", QByteArray("\x00\x00\x0b\x13\x00\x00\x0b\x13\x01", 9)));
    {
      auto m = meta(dirty, "application/x-putgd-capture");
      m["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", dirty.size()}, {"identity", "m1"},
          {"logical", QJsonArray{10, 20, 32, 24}}, {"native", QJsonArray{0, 0, 32, 24}}, {"density", 1.0}, {"rotation", 0}}};
      m["selection"] = QJsonArray{10, 20, 32, 24};
      const auto res = gnome::decodeTransfer(m, dirty, "synthetic-request", {});
      QVERIFY(!res.error);
      QVERIFY(!res.payload.encodedPng.isEmpty());
      QVERIFY(res.payload.encodedPng.size() < dirty.size());
      QSize verified;
      QVERIFY(!inspectSanitizedPng(res.payload.encodedPng, &verified));
      QCOMPARE(verified, rgb.size());
      for (const char* forbidden : {"gnome-screenshot", "CANARY", "tEXt", "iTXt", "eXIf", "tIME", "iCCP", "pHYs"})
        QVERIFY2(!res.payload.encodedPng.contains(forbidden), forbidden);
      const QImage roundtrip = QImage::fromData(res.payload.encodedPng, "PNG");
      QCOMPARE(roundtrip.convertToFormat(QImage::Format_ARGB32), rgb.convertToFormat(QImage::Format_ARGB32));
    }

    // 2. Cropped selection (logicalRect != selection) does not reuse the uncropped frame bytes.
    {
      auto m = meta(dirty, "application/x-putgd-capture");
      m["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", dirty.size()}, {"identity", "m1"},
          {"logical", QJsonArray{10, 20, 32, 24}}, {"native", QJsonArray{0, 0, 32, 24}}, {"density", 1.0}, {"rotation", 0}}};
      m["selection"] = QJsonArray{12, 22, 20, 16};
      const auto res = gnome::decodeTransfer(m, dirty, "synthetic-request", {});
      QVERIFY(!res.error);
      QVERIFY(res.payload.encodedPng.isEmpty());
      QCOMPARE(res.payload.image.size(), QSize(20, 16));
    }

    // 3. RGBA capture with hidden non-zero RGB under alpha == 0 is refused passthrough,
    //    while RGBA with zeroed transparent pixels passes through cleanly.
    {
      QImage hidden(16, 12, QImage::Format_ARGB32);
      hidden.fill(qRgba(10, 20, 30, 255));
      hidden.setPixel(2, 3, qRgba(210, 140, 70, 0));
      const QByteArray hiddenPng = encode(hidden);
      QVERIFY(!hiddenPng.isEmpty());
      auto m = meta(hiddenPng, "application/x-putgd-capture");
      m["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", hiddenPng.size()}, {"identity", "w1"},
          {"logical", QJsonArray{0, 0, 16, 12}}, {"native", QJsonArray{0, 0, 16, 12}}, {"density", 1.0}, {"rotation", 0}}};
      m["selection"] = QJsonArray{0, 0, 16, 12};
      const auto res = gnome::decodeTransfer(m, hiddenPng, "synthetic-request", {});
      QVERIFY(!res.error);
      QVERIFY(res.payload.encodedPng.isEmpty());
      // Premultiplied image must never bypass the alpha check.
      QVERIFY(sanitizePngBytes(hiddenPng, hidden.convertToFormat(QImage::Format_ARGB32_Premultiplied)).isEmpty());

      QImage cleanAlpha(16, 12, QImage::Format_ARGB32);
      cleanAlpha.fill(qRgba(10, 20, 30, 255));
      cleanAlpha.setPixel(2, 3, qRgba(0, 0, 0, 0));
      const QByteArray cleanPng = insertBeforeIend(encode(cleanAlpha), makeChunk("tEXt", QByteArray("Software\0CANARY", 15)));
      auto m2 = meta(cleanPng, "application/x-putgd-capture");
      m2["frames"] = QJsonArray{QJsonObject{{"offset", 0}, {"length", cleanPng.size()}, {"identity", "w1"},
          {"logical", QJsonArray{0, 0, 16, 12}}, {"native", QJsonArray{0, 0, 16, 12}}, {"density", 1.0}, {"rotation", 0}}};
      m2["selection"] = QJsonArray{0, 0, 16, 12};
      const auto res2 = gnome::decodeTransfer(m2, cleanPng, "synthetic-request", {});
      QVERIFY(!res2.error);
      QVERIFY(!res2.payload.encodedPng.isEmpty());
      QVERIFY(!inspectSanitizedPng(res2.payload.encodedPng));
      QVERIFY(!res2.payload.encodedPng.contains("CANARY"));
    }
  }
};

QTEST_GUILESS_MAIN(GnomeBridgeTest)
#include "test_gnome_bridge.moc"
