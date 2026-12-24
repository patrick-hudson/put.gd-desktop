#include "platform/gnome/GnomeProtocol.h"
#include <QTest>
#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>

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
};

QTEST_GUILESS_MAIN(GnomeBridgeTest)
#include "test_gnome_bridge.moc"
