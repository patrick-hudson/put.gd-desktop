// Pure-C++ PaddleEngine unit and end-to-end ONNX Runtime tests (#2364).
// Runs in CI without network access or external weights using tiny generated
// valid ONNX opset-13 models (PaddleTestModels.h).
#include "editor/QuickRedact.h"
#include "editor/TextLayer.h"
#include "ocr/Confinement.h"
#include "ocr/OrtLoader.h"
#include "ocr/PaddleEngine.h"
#include "ocr/Recognize.h"
#include "ocr/Words.h"
#include "../fixtures/ocr/PaddleTestModels.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace putgd::ocr;
namespace {

struct Rgb {
 uint8_t r = 255, g = 255, b = 255;
};

struct TestCanvas {
 int width = 0, height = 0;
 QByteArray grey;
 QByteArray rgb;
 TestCanvas(int w, int h, Rgb bg = {255, 255, 255})
     : width(w), height(h), grey(qsizetype(w) * h, char(255)), rgb(qsizetype(w) * h * 3, char(255)) {
  const uint8_t g = uint8_t((bg.r * 77 + bg.g * 150 + bg.b * 29) >> 8);
  grey.fill(char(g));
  for (int i = 0; i < w * h; ++i) {
   rgb[3 * i] = char(bg.r);
   rgb[3 * i + 1] = char(bg.g);
   rgb[3 * i + 2] = char(bg.b);
  }
 }
 void fillRect(const QRect& r, Rgb c) {
  const uint8_t g = uint8_t((c.r * 77 + c.g * 150 + c.b * 29) >> 8);
  for (int y = std::max(0, r.top()); y <= std::min(height - 1, r.bottom()); ++y) {
   for (int x = std::max(0, r.left()); x <= std::min(width - 1, r.right()); ++x) {
    grey[qsizetype(y) * width + x] = char(g);
    const qsizetype off = qsizetype(y * width + x) * 3;
    rgb[off] = char(c.r);
    rgb[off + 1] = char(c.g);
    rgb[off + 2] = char(c.b);
   }
  }
 }
 void drawEmoji(const EmojiTemplates& t, int index, const QRect& at) {
  const int side = t.side();
  const uint8_t* p = t.pixels(index);
  for (int y = 0; y < at.height(); ++y) {
   for (int x = 0; x < at.width(); ++x) {
    const uint8_t* q = p + 4 * ((y * side / at.height()) * side + x * side / at.width());
    char* o = rgb.data() + 3 * (qsizetype(at.y() + y) * width + at.x() + x);
    for (int c = 0; c < 3; ++c) o[c] = char(q[c] + (255 - q[3]) * uchar(o[c]) / 255);
    grey[qsizetype(at.y() + y) * width + at.x() + x] = char((uchar(o[0]) * 77 + uchar(o[1]) * 150 + uchar(o[2]) * 29) >> 8);
   }
  }
 }
 GreyView greyView() const { return {reinterpret_cast<const uint8_t*>(grey.constData()), width, height, width}; }
 ColourView colourView() const { return {reinterpret_cast<const uint8_t*>(rgb.constData()), width, height, width * 3, {}}; }
};

int findEmojiIndex(const EmojiTemplates& t, const QString& text, int style = 0) {
 for (int i = 0; i < t.count(); ++i) {
  if (t.text(i) == text && t.style(i) == style) return i;
 }
 return -1;
}

} // namespace

class PaddleEngineTests final : public QObject {
 Q_OBJECT
private slots:
 void dbNetResizeAndCclUnclipAndFiltering() {
  // Resize preserves aspect ratio and rounds to multiples of 32 (>= 32), only downscaling past limit.
  QCOMPARE(paddle::dbNetResizeSize(1920, 1080, 768), QSize(768, 448));
  QCOMPARE(paddle::dbNetResizeSize(320, 120, 768), QSize(320, 128));
  QCOMPARE(paddle::dbNetResizeSize(20, 10, 768), QSize(32, 32));
  QCOMPARE(paddle::dbNetResizeSize(0, 100, 768), QSize());

  // Build a 128x64 probability map containing:
  // 1) Solid high-confidence rectangle (10..50, 10..17): area=41*8=328, score=0.90 -> kept & unclipped.
  // 2) Hollow/jagged ring (70..100, 10..24) where exposedEdges > 2*(bw+bh) -> perimeter clamped to 2*(bw+bh).
  // 3) Low-score blob (10..30, 40..47) with prob=0.40 (>0.30 thresh, <0.50 boxThresh) -> filtered out.
  // 4) Tiny 1px speck + NaN pixel -> safely ignored.
  const int W = 128, H = 64;
  std::vector<float> prob(size_t(W * H), 0.05f);
  for (int y = 10; y <= 17; ++y)
   for (int x = 10; x <= 50; ++x) prob[size_t(y * W + x)] = 0.90f;

  // Hollow ring with internal hole (many exposed edges): 31x15 outer, 25x9 hole removed.
  for (int y = 10; y <= 24; ++y) {
   for (int x = 70; x <= 100; ++x) {
    const bool innerHole = (x >= 73 && x <= 97 && y >= 13 && y <= 21);
    if (!innerHole) prob[size_t(y * W + x)] = 0.85f;
   }
  }
  // Low-score blob (< detBoxThreshold 0.5).
  for (int y = 40; y <= 47; ++y)
   for (int x = 10; x <= 30; ++x) prob[size_t(y * W + x)] = 0.40f;
  // Tiny 1x2 speck and NaN pixel.
  prob[size_t(55 * W + 100)] = 0.95f;
  prob[size_t(56 * W + 100)] = 0.95f;
  prob[size_t(55 * W + 110)] = std::numeric_limits<float>::quiet_NaN();

  PaddleOptions opts;
  opts.detThreshold = 0.3f;
  opts.detBoxThreshold = 0.5f;
  opts.detUnclipRatio = 1.5f;
  PaddleTile tile{QRect(0, 0, 256, 128), false, false, false, false};

  auto boxes = paddle::extractDbNetBoxes(prob.data(), W, H, tile, opts);
  QCOMPARE(boxes.size(), 2);
  paddle::sortReadingOrder(boxes);

  // Box 0: solid 41x8 blob expanded via unclip (distance = 328*1.5/(2*(41+8)) = 5.02 map px)
  // and scaled 2x into 256x128 tile space -> strictly larger than raw [20..102, 20..36].
  QVERIFY(boxes[0].rect.left() < 20);
  QVERIFY(boxes[0].rect.right() > 102);
  QVERIFY(boxes[0].rect.top() < 20);
  QVERIFY(boxes[0].rect.bottom() > 36);
  QVERIFY(boxes[0].score >= 0.89f);

  // Box 1: hollow ring has area = 31*15 - 25*9 = 240, 2*(bw+bh) = 92, exposedEdges = 92 + 68 = 160.
  // Clamping perimeter to min(160, 92) = 92 produces distance = 240*1.5/92 = 3.91 map px (~7.8 source px)
  // instead of under-expanding to 2.25 map px (~4.5 source px).
  QVERIFY2(boxes[1].rect.left() <= 134, qPrintable(QStringLiteral("left=%1").arg(boxes[1].rect.left())));
  QVERIFY2(boxes[1].rect.top() <= 14, qPrintable(QStringLiteral("top=%1").arg(boxes[1].rect.top())));

  // Bounded extraction (S11): extractDbNetBoxes enforces detMaxBoxes during
  // extraction, retains the highest-scoring detections, and propagates truncated.
  std::vector<float> manyProb(size_t(W * H), 0.05f);
  const float scores[5] = {0.60f, 0.95f, 0.70f, 0.88f, 0.65f};
  for (int i = 0; i < 5; ++i) {
   const int x0 = 6 + i * 24;
   for (int y = 10; y <= 18; ++y)
    for (int x = x0; x <= x0 + 12; ++x) manyProb[size_t(y * W + x)] = scores[i];
  }
  PaddleOptions capOpts = opts;
  capOpts.detMaxBoxes = 2;
  bool capped = false;
  const auto topTwo = paddle::extractDbNetBoxes(manyProb.data(), W, H, tile, capOpts, &capped);
  QVERIFY(capped);
  QCOMPARE(topTwo.size(), 2);
  QVERIFY(std::min(topTwo[0].score, topTwo[1].score) >= 0.87f);
 }

 void readingOrderSortIsDeterministicAndStrictWeak() {
  // Slightly jittered y-coordinates on two visual lines + third line below.
  QList<PaddleBox> boxes{
      {QRect(300, 102, 80, 20), 0.9f, false},
      {QRect(20, 100, 90, 20), 0.9f, false},
      {QRect(150, 98, 90, 22), 0.9f, false},
      {QRect(200, 20, 70, 18), 0.9f, false},
      {QRect(30, 22, 80, 18), 0.9f, false},
      {QRect(50, 200, 120, 20), 0.9f, false},
  };
  paddle::sortReadingOrder(boxes);
  QCOMPARE(boxes.size(), 6);
  // Row 0 (y ~ 20): x=30 then x=200
  QCOMPARE(boxes[0].rect.left(), 30);
  QCOMPARE(boxes[1].rect.left(), 200);
  // Row 1 (y ~ 100): x=20, x=150, x=300
  QCOMPARE(boxes[2].rect.left(), 20);
  QCOMPARE(boxes[3].rect.left(), 150);
  QCOMPARE(boxes[4].rect.left(), 300);
  // Row 2 (y ~ 200): x=50
  QCOMPARE(boxes[5].rect.left(), 50);
 }

 void ctcGreedyDecodeEdgeCases() {
  // Dictionary with ASCII + multi-byte UTF-8 characters (index 0 = blank, 1..4 = dict).
  const QStringList vocab = paddle::parseDictionary(QByteArray("\xEF\xBB\xBF" "a\r\nb\né\n新\n"));
  QCOMPARE(vocab.size(), 5);
  QCOMPARE(vocab[0], QString());
  QCOMPARE(vocab[1], QStringLiteral("a"));
  QCOMPARE(vocab[3], QString::fromUtf8("é"));
  QCOMPARE(vocab[4], QString::fromUtf8("新"));

  // numClasses = 6 = vocab.size() + 1 => class 5 auto-maps to space " ".
  // Timesteps (T=10): blank, 'a', 'a'(repeat), blank, 'a'(new!), ' '(5), 'é'(3), '新'(4), blank, 'b'(2)
  const int T = 10, C = 6;
  std::vector<float> probs(size_t(T * C), 0.01f);
  const auto setStep = [&](int t, int cls, float val) {
   for (int c = 0; c < C; ++c) probs[size_t(t * C + c)] = (1.0f - val) / float(C - 1);
   probs[size_t(t * C + cls)] = val;
  };
  setStep(0, 0, 0.95f);
  setStep(1, 1, 0.80f);
  setStep(2, 1, 0.92f); // repeated 'a' merges into [1, 3) with max confidence 0.92
  setStep(3, 0, 0.95f);
  setStep(4, 1, 0.90f); // separated by blank -> second 'a'
  setStep(5, 5, 0.88f); // auto-mapped space token
  setStep(6, 3, 0.91f); // 'é'
  setStep(7, 4, 0.93f); // '新'
  setStep(8, 0, 0.99f);
  setStep(9, 2, 0.85f); // 'b'

  const auto tokens = paddle::decodeCtcGreedy(probs.data(), T, C, vocab);
  QCOMPARE(tokens.size(), 6);
  QCOMPARE(tokens[0].text, QStringLiteral("a"));
  QCOMPARE(tokens[0].startStep, 1);
  QCOMPARE(tokens[0].endStep, 3);
  QVERIFY(std::abs(tokens[0].confidence - 0.92f) < 0.01f);
  QCOMPARE(tokens[1].text, QStringLiteral("a"));
  QCOMPARE(tokens[2].text, QStringLiteral(" "));
  QCOMPARE(tokens[3].text, QString::fromUtf8("é"));
  QCOMPARE(tokens[4].text, QString::fromUtf8("新"));
  QCOMPARE(tokens[5].text, QStringLiteral("b"));

  // Raw logits (outside [0, 1]) are softmaxed cleanly.
  std::vector<float> logits(size_t(2 * C), -5.0f);
  logits[0 * C + 1] = 10.0f; // 'a' -> softmax ~ 1.0
  logits[1 * C + 2] = 6.0f;  // 'b' -> softmax ~ 1.0
  const auto fromLogits = paddle::decodeCtcGreedy(logits.data(), 2, C, vocab);
  QCOMPARE(fromLogits.size(), 2);
  QCOMPARE(fromLogits[0].text, QStringLiteral("a"));
  QVERIFY(fromLogits[0].confidence > 0.99f);
  QCOMPARE(fromLogits[1].text, QStringLiteral("b"));

  // All-blank & out-of-range class index (C > vocab.size() + 1) never crash.
  std::vector<float> allBlank(size_t(4 * C), 0.0f);
  for (int t = 0; t < 4; ++t) allBlank[size_t(t * C + 0)] = 1.0f;
  QVERIFY(paddle::decodeCtcGreedy(allBlank.data(), 4, C, vocab).isEmpty());

  const int hugeC = 10;
  std::vector<float> oob(size_t(2 * hugeC), 0.0f);
  oob[0 * hugeC + 9] = 1.0f; // out-of-range class 9
  oob[1 * hugeC + 1] = 1.0f; // valid 'a'
  const auto oobDecoded = paddle::decodeCtcGreedy(oob.data(), 2, hugeC, vocab);
  QCOMPARE(oobDecoded.size(), 1);
  QCOMPARE(oobDecoded[0].text, QStringLiteral("a"));
 }

 void subLineWordAndSymbolSlicingWithQuickRedactAndEmoji() {
  // Simulate a 420x22 line at (20, 40) containing:
  // "user: ops@testcorp.dev" (explicit space) + wide visual gap (no space token) + synthetic ghp_ token.
  const QString syntheticToken = QStringLiteral("ghp_") + QStringLiteral("a1B2c3D4e5F6").repeated(3);
  const QRect cropRect(20, 40, 620, 22);
  const QSize imgSize(700, 120);

  QList<PaddleSpanToken> spans;
  double x = 4.0;
  const double charW = 8.0;
  const auto pushWord = [&](const QString& s, float conf = 0.95f) {
   for (const QChar ch : s) {
    spans.append({QString(ch), conf, x, x + 5.0, 4.0});
    x += charW;
   }
  };
  pushWord(QStringLiteral("ops@testcorp.dev"));
  spans.append({QStringLiteral(" "), 0.90f, x, x + 5.0, 4.0});
  x += charW;
  pushWord(QStringLiteral("ready"));
  // Wide visual gap (~36 px > 0.95 * 22 = 20.9 px) with NO explicit space token!
  x += 36.0;
  pushWord(syntheticToken);

  const QList<Word> words = paddle::sliceSpanWords(spans, cropRect, imgSize, 0);
  QCOMPARE(words.size(), 3);
  QCOMPARE(words[0].text, QStringLiteral("ops@testcorp.dev"));
  QCOMPARE(words[1].text, QStringLiteral("ready"));
  QCOMPARE(words[2].text, syntheticToken);

  // Verify tight, monotonic, non-overlapping boxes and exact UTF-16 symbol spelling invariant.
  for (int i = 0; i < words.size(); ++i) {
   QVERIFY(!words[i].rect.isEmpty());
   QVERIFY(QRect(0, 0, imgSize.width(), imgSize.height()).contains(words[i].rect));
   QVERIFY(words[i].confidence >= 94.0f);
   int spelledLen = 0;
   for (const auto& sym : words[i].symbols) {
    QVERIFY(!sym.rect.isEmpty());
    QVERIFY(words[i].rect.contains(sym.rect));
    spelledLen += sym.length;
   }
   QCOMPARE(spelledLen, int(words[i].text.size()));
   if (i > 0) QVERIFY(words[i].rect.left() > words[i - 1].rect.right());
  }

  // Verify QuickRedact finds BOTH the email and the synthetic key with tight individual boxes!
  QList<putgd::editor::RecognizedWord> candidates;
  for (const auto& w : words) candidates.append({w.text, w.rect, int(std::lround(w.confidence)), 0, false});
  QList<putgd::editor::RecognizedCode> none;
  putgd::editor::TextLayer::exclude(candidates, none, {});
  const auto found = putgd::editor::quickRedact::find(candidates, {QStringLiteral("email"), QStringLiteral("key")});
  bool gotEmail = false, gotKey = false;
  for (const auto& m : found) {
   QStringList texts;
   for (int idx : m.words) texts.append(candidates[idx].text);
   if (m.category == QLatin1String("email") && texts.contains(QStringLiteral("ops@testcorp.dev"))) gotEmail = true;
   if (m.category == QLatin1String("key") && texts.contains(syntheticToken)) gotKey = true;
  }
  QVERIFY(gotEmail);
  QVERIFY(gotKey);

  // Verify placeEmoji splits a word using our per-symbol CTC boxes cleanly ("IW" -> "I ❤️").
  Recognition rec;
  rec.lines = {{QRect(20, 40, 120, 22), 0, 0, false}};
  QList<PaddleSpanToken> emojiSpans{
      {QStringLiteral("I"), 0.96f, 2.0, 10.0, 4.0},
      {QStringLiteral("W"), 0.40f, 16.0, 34.0, 4.0},
  };
  rec.words = paddle::sliceSpanWords(emojiSpans, QRect(20, 40, 60, 22), QSize(200, 100), 0);
  QCOMPARE(rec.words.size(), 1);
  QCOMPARE(rec.words[0].text, QStringLiteral("IW"));
  QCOMPARE(rec.words[0].symbols.size(), 2);
  const QRect wBox = rec.words[0].symbols[1].rect;
  placeEmoji(rec, {EmojiHit{QString::fromUtf8("\u2764\ufe0f"), wBox, 0.02}});
  QCOMPARE(copiedText(rec), QString::fromUtf8("I\u2764\ufe0f"));

  // Sparse-line gap splitting (S9): two widely separated single-character tokens
  // with NO explicit space token must still split into two separate words instead
  // of letting the gap itself inflate medianPitch.
  const QList<PaddleSpanToken> sparseSpans{
      {QStringLiteral("A"), 0.95f, 4.0, 12.0, 4.0},
      {QStringLiteral("B"), 0.95f, 96.0, 104.0, 4.0},
  };
  const QList<Word> sparseWords = paddle::sliceSpanWords(sparseSpans, QRect(10, 20, 140, 22), QSize(200, 100), 0);
  QCOMPARE(sparseWords.size(), 2);
  QCOMPARE(sparseWords[0].text, QStringLiteral("A"));
  QCOMPARE(sparseWords[1].text, QStringLiteral("B"));
 }

 void tilingPlanAndDeduplicationFor24MpAndTallScroll() {
  PaddleOptions opts;

  // Normal 1080p / 4K screenshots do NOT tile (single pass).
  const auto fhd = paddle::planTiles(1920, 1080, opts);
  QCOMPARE(fhd.size(), 1);
  QCOMPARE(fhd[0].rect, QRect(0, 0, 1920, 1080));
  QVERIFY(!fhd[0].internalLeft && !fhd[0].internalRight && !fhd[0].internalTop && !fhd[0].internalBottom);

  const auto uhd = paddle::planTiles(3840, 2160, opts);
  QCOMPARE(uhd.size(), 1);

  // 24 MP (6000x4000) tiles into an overlapping grid covering every pixel.
  const auto tiles24 = paddle::planTiles(6000, 4000, opts);
  QVERIFY(tiles24.size() >= 6);
  int minX = 6000, maxX = 0, minY = 4000, maxY = 0;
  for (const auto& t : tiles24) {
   QVERIFY(t.rect.width() <= opts.tileMaxSide);
   QVERIFY(t.rect.height() <= opts.tileMaxSide);
   minX = std::min(minX, t.rect.left());
   maxX = std::max(maxX, t.rect.right() + 1);
   minY = std::min(minY, t.rect.top());
   maxY = std::max(maxY, t.rect.bottom() + 1);
   QCOMPARE(t.internalLeft, t.rect.left() > 0);
   QCOMPARE(t.internalRight, t.rect.right() + 1 < 6000);
   QCOMPARE(t.internalTop, t.rect.top() > 0);
   QCOMPARE(t.internalBottom, t.rect.bottom() + 1 < 4000);
  }
  QCOMPARE(minX, 0);
  QCOMPARE(maxX, 6000);
  QCOMPARE(minY, 0);
  QCOMPARE(maxY, 4000);

  // Tall scrolling capture (1200x12000) tiles vertically only.
  const auto tall = paddle::planTiles(1200, 12000, opts);
  QVERIFY(tall.size() >= 5);
  for (const auto& t : tall) {
   QCOMPARE(t.rect.left(), 0);
   QCOMPARE(t.rect.width(), 1200);
   QVERIFY(t.rect.height() <= opts.tileMaxSide);
  }

  // Deduplication suppresses an internal-edge clipped fragment when an unclipped box covers it,
  // and merges near-identical overlap detections while keeping distinct lines.
  QList<PaddleBox> raw{
      {QRect(2000, 500, 80, 24), 0.90f, true, PaddleEdgeRight},  // clipped fragment at internal tile edge
      {QRect(1980, 498, 160, 26), 0.88f, false, PaddleEdgeNone}, // full unclipped line from overlapping tile
      {QRect(1982, 500, 156, 24), 0.85f, false, PaddleEdgeNone}, // duplicate unclipped box in overlap band
      {QRect(1980, 560, 140, 24), 0.91f, false, PaddleEdgeNone}, // distinct next line
  };
  const auto dedup = paddle::deduplicateTileBoxes(raw);
  QCOMPARE(dedup.size(), 2);
  QVERIFY(!dedup[0].touchesInternalEdge);
  QVERIFY(!dedup[1].touchesInternalEdge);
  QVERIFY((dedup[0].rect == QRect(1980, 498, 160, 26) && dedup[1].rect == QRect(1980, 560, 140, 24)) ||
          (dedup[1].rect == QRect(1980, 498, 160, 26) && dedup[0].rect == QRect(1980, 560, 140, 24)));

  // Continuous line crossing 1 and 2 horizontal tile boundaries (S2): complementary
  // clipped seam fragments stitch into one united crop rect without duplication.
  QList<PaddleBox> seamBoxes{
      {QRect(1500, 500, 628, 24), 0.90f, true, PaddleEdgeRight},                      // tile 0: [1500..2127]
      {QRect(1936, 499, 2128, 26), 0.92f, true, PaddleEdgeLeft | PaddleEdgeRight},    // tile 1: [1936..4063]
      {QRect(3872, 500, 728, 24), 0.91f, true, PaddleEdgeLeft},                       // tile 2: [3872..4599]
      {QRect(1950, 580, 120, 24), 0.89f, false, PaddleEdgeNone},                      // unrelated line below
  };
  const auto stitched = paddle::deduplicateTileBoxes(seamBoxes);
  QCOMPARE(stitched.size(), 2);
  bool foundUnited = false;
  for (const auto& b : stitched) {
   if (b.rect.top() <= 500) {
    QCOMPARE(b.rect, QRect(QPoint(1500, 499), QPoint(4599, 524)));
    QVERIFY(!b.touchesInternalEdge);
    QCOMPARE(b.internalEdges, uint8_t(PaddleEdgeNone));
    foundUnited = true;
   }
  }
  QVERIFY(foundUnited);

  // Mixed-axis stitching (S15): B and C stitch vertically and acquire PaddleEdgeLeft,
  // which must then re-index and stitch horizontally with A on the next pass.
  QList<PaddleBox> mixedAxis{
      {QRect(QPoint(0, 100), QPoint(220, 139)), 0.90f, true, PaddleEdgeRight},
      {QRect(QPoint(210, 112), QPoint(400, 135)), 0.91f, true, PaddleEdgeBottom},
      {QRect(QPoint(199, 132), QPoint(400, 155)), 0.92f, true, PaddleEdgeTop | PaddleEdgeLeft},
  };
  const auto mixedStitched = paddle::deduplicateTileBoxes(mixedAxis);
  QCOMPARE(mixedStitched.size(), 1);
  QCOMPARE(mixedStitched[0].rect, QRect(QPoint(0, 100), QPoint(400, 155)));
  QVERIFY(!mixedStitched[0].touchesInternalEdge);
  QCOMPARE(mixedStitched[0].internalEdges, uint8_t(PaddleEdgeNone));
 }

 void modelDiscoveryAndFailClosedValidation() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());

  PaddleModelFiles files;
  QString err;

  // Missing directory fails closed.
  QVERIFY(!paddle::discoverModels(dir.filePath(QStringLiteral("missing")), files, err));
  QVERIFY(!err.isEmpty());
  QVERIFY(safeModelDirectory(dir.filePath(QStringLiteral("missing"))).isEmpty());
  QVERIFY(safeModelDirectory(QStringLiteral("relative/path")).isEmpty());
  QVERIFY(safeModelDirectory(QStringLiteral("/")).isEmpty());
  QVERIFY(safeModelDirectory(QDir::homePath()).isEmpty());

  // Symlink directory (leaf AND intermediate parent) refused by safeModelDirectory and discoverModels (S1).
  const QString realParent = dir.filePath(QStringLiteral("parent"));
  const QString realDir = realParent + QStringLiteral("/real");
  QVERIFY(QDir().mkpath(realParent));
  QVERIFY(testmodels::writeSyntheticModelDir(realDir));
  const QString linkDir = dir.filePath(QStringLiteral("link"));
  QVERIFY(QFile::link(realDir, linkDir));
  QVERIFY(safeModelDirectory(linkDir).isEmpty());
  QVERIFY(!paddle::discoverModels(linkDir, files, err));
  const QString linkParent = dir.filePath(QStringLiteral("link_parent"));
  QVERIFY(QFile::link(realParent, linkParent));
  const QString throughLinkParent = linkParent + QStringLiteral("/real");
  QVERIFY(safeModelDirectory(throughLinkParent).isEmpty());
  QVERIFY(!paddle::discoverModels(throughLinkParent, files, err));
  QString canonicalOut;
  int readerLockFd = -1;
  const int openedFd = openSafeModelDirectory(realDir, canonicalOut, &readerLockFd);
  QVERIFY(openedFd >= 0);
  QVERIFY(readerLockFd >= 0);
  // Sol R4 #2: helper must retain ONLY a strictly read-only descriptor for the lock.
  QCOMPARE(::fcntl(readerLockFd, F_GETFL) & O_ACCMODE, O_RDONLY);
  QCOMPARE(::write(readerLockFd, "x", 1), ssize_t(-1));
  QCOMPARE(errno, EBADF);
  ::close(openedFd);
  ::close(readerLockFd);
  QCOMPARE(canonicalOut, QFileInfo(realDir).canonicalFilePath());
  QCOMPARE(safeModelDirectory(realDir), QFileInfo(realDir).canonicalFilePath());

  // Sol S3: world-writable parent or leaf directory must be refused by the helper's
  // openSafeModelDirectory(), matching PaddleModel's ownership/privacy policy.
  {
   QCOMPARE(::chmod(QFile::encodeName(realDir).constData(), 0777), 0);
   const auto restoreLeaf = qScopeGuard([&] { ::chmod(QFile::encodeName(realDir).constData(), 0700); });
   QVERIFY(safeModelDirectory(realDir).isEmpty());
   int badLock = -1;
   QCOMPARE(openSafeModelDirectory(realDir, canonicalOut, &badLock), -1);
   QCOMPARE(badLock, -1);
  }
  {
   QCOMPARE(::chmod(QFile::encodeName(realParent).constData(), 0777), 0);
   const auto restoreParent = qScopeGuard([&] { ::chmod(QFile::encodeName(realParent).constData(), 0700); });
   QVERIFY(safeModelDirectory(realDir).isEmpty());
   int badLock = -1;
   QCOMPARE(openSafeModelDirectory(realDir, canonicalOut, &badLock), -1);
   QCOMPARE(badLock, -1);
  }
  // Sol R5 #1: FIFO planted at the helper's reader lock must fail immediately without blocking.
  {
   const QString lockPath = realParent + QStringLiteral("/.putgd-rd-real.lock");
   QFile::remove(lockPath);
   QCOMPARE(::mkfifo(QFile::encodeName(lockPath).constData(), 0600), 0);
   const auto removeFifo = qScopeGuard([&] { QFile::remove(lockPath); });
   int badLock = -1;
   QCOMPARE(openSafeModelDirectory(realDir, canonicalOut, &badLock), -1);
   QCOMPARE(badLock, -1);
  }

  // Valid directory discovers det.onnx, rec.onnx, ppocrv5_en_dict.txt.
  QVERIFY2(paddle::discoverModels(realDir, files, err), qPrintable(err));
  QVERIFY(!files.detIsOrt);
  QVERIFY(!files.recIsOrt);
  QVERIFY(files.detPath.endsWith(QLatin1String("/det.onnx")));
  QVERIFY(files.recPath.endsWith(QLatin1String("/rec.onnx")));

  // Pre-optimized .ort files take priority over .onnx when both are present.
  {
   QFile f(realDir + QStringLiteral("/det.ort"));
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("ort-stub");
  }
  QVERIFY(paddle::discoverModels(realDir, files, err));
  QVERIFY(files.detIsOrt);
  QVERIFY(files.detPath.endsWith(QLatin1String("/det.ort")));
  QFile::remove(realDir + QStringLiteral("/det.ort"));

  // Symlink model file inside modelDir is strictly refused.
  const QString symDir = dir.filePath(QStringLiteral("sym_file"));
  QVERIFY(testmodels::writeSyntheticModelDir(symDir));
  QVERIFY(QFile::remove(symDir + QStringLiteral("/det.onnx")));
  QVERIFY(QFile::link(realDir + QStringLiteral("/det.onnx"), symDir + QStringLiteral("/det.onnx")));
  QVERIFY(!paddle::discoverModels(symDir, files, err));
  QVERIFY(err.contains(QLatin1String("symlink_refused")));

  // Missing ORT library fails closed cleanly with engine_unavailable.
  TestCanvas canvas(160, 64);
  PaddleOptions badOrt;
  badOrt.modelDir = realDir;
  badOrt.ortCandidates = {QStringLiteral("/nonexistent/putgd/libonnxruntime.so.1")};
  PaddleEngine badOrtEngine(badOrt);
  JobOptions jobOpts;
  jobOpts.directories.clear();
  const JobResult missingOrtRes = recognizeImage(canvas.greyView(), jobOpts, &badOrtEngine);
  QCOMPARE(missingOrtRes.error, QStringLiteral("engine_unavailable"));

  // Language contract validation (S5): PP-OCRv6 Tiny covers English, Simplified
  // Chinese, and covered Latin-script languages; uncovered scripts fail closed.
  {
   JobOptions rusOnly = jobOpts;
   rusOnly.languages = {QStringLiteral("rus")};
   rusOnly.strictLanguages = false;
   const JobResult res = recognizeImage(canvas.greyView(), rusOnly, &badOrtEngine);
   QCOMPARE(res.error, QStringLiteral("language_unavailable"));
   QCOMPARE(res.failedLanguage, QStringLiteral("rus"));
  }
  {
   JobOptions strictMixed = jobOpts;
   strictMixed.languages = {QStringLiteral("eng"), QStringLiteral("rus")};
   strictMixed.strictLanguages = true;
   const JobResult res = recognizeImage(canvas.greyView(), strictMixed, &badOrtEngine);
   QCOMPARE(res.error, QStringLiteral("language_unavailable"));
   QCOMPARE(res.failedLanguage, QStringLiteral("rus"));
  }
  {
   JobOptions emptyLangs = jobOpts;
   emptyLangs.languages.clear();
   const JobResult res = recognizeImage(canvas.greyView(), emptyLangs, &badOrtEngine);
   QCOMPARE(res.error, QStringLiteral("language_unavailable"));
  }
  {
   JobOptions dupLangs = jobOpts;
   dupLangs.languages = {QStringLiteral("eng"), QStringLiteral("eng")};
   const JobResult res = recognizeImage(canvas.greyView(), dupLangs, &badOrtEngine);
   QCOMPARE(res.error, QStringLiteral("language_unavailable"));
   QCOMPARE(res.failedLanguage, QStringLiteral("eng"));
  }
 }

 void endToEndSyntheticOnnxInferenceAndInvalidModelGuards() {
  const OrtRuntime& rt = OrtRuntime::shared();
  const bool requireOrt = qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT") == 1;
  if (!rt.available()) {
   if (requireOrt) QFAIL(qPrintable(QStringLiteral("PUTGD_REQUIRE_ORT=1 but ORT unavailable: ") + rt.error()));
   QSKIP("no compatible ONNX Runtime installed on this host");
  }

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString modelDir = dir.filePath(QStringLiteral("models"));
  QVERIFY(testmodels::writeSyntheticModelDir(modelDir));

  // 1. End-to-end recognition on a white canvas with colored ink blocks matching our synthetic rec.onnx:
  //    Dark red ('H') + Dark green ('I') + Dark blue (' ') + Black ('O') on line 0, plus a real heart emoji!
  TestCanvas canvas(320, 128, Rgb{255, 255, 255});
  const Rgb darkRed{180, 10, 10};
  const Rgb darkGreen{10, 180, 10};
  const Rgb darkBlue{10, 10, 180};
  const Rgb black{10, 10, 10};

  // Draw one continuous line (height 24px, y=40..63): H(20..35), I(36..51), ' '(52..67), O(68..83).
  canvas.fillRect(QRect(20, 40, 16, 24), darkRed);
  canvas.fillRect(QRect(36, 40, 16, 24), darkGreen);
  canvas.fillRect(QRect(52, 40, 16, 24), darkBlue);
  canvas.fillRect(QRect(68, 40, 16, 24), black);

  const auto& templates = EmojiTemplates::builtIn();
  const int heart = findEmojiIndex(templates, QString::fromUtf8("\u2764\ufe0f"));
  QVERIFY(heart >= 0);
  canvas.drawEmoji(templates, heart, QRect(110, 42, 22, 20));

  PaddleOptions opts;
  opts.modelDir = modelDir;
  opts.intraOpThreads = 1;
  PaddleEngine engine(opts);

  JobOptions jobOpts;
  jobOpts.directories.clear(); // proves Tesseract is never touched
  jobOpts.words = true;
  jobOpts.candidates = true;
  jobOpts.colour = canvas.colourView();
  jobOpts.emojiTemplates = &templates;

  const JobResult job = recognizeImage(canvas.greyView(), jobOpts, &engine);
  QVERIFY2(job.error.isEmpty(), qPrintable(job.error));
  QVERIFY2(job.engineVersion.startsWith(QLatin1String("PaddleOCR/ORT")), qPrintable(job.engineVersion));
  QCOMPARE(job.used, QStringList{QStringLiteral("eng")});
  QVERIFY2(job.text.contains(QLatin1String("HI")), qPrintable(job.text));
  QVERIFY2(job.text.contains(QLatin1String("O")), qPrintable(job.text));
  QVERIFY2(job.text.contains(QString::fromUtf8("\u2764\ufe0f")), qPrintable(job.text));

  // Verify sub-line Word & Symbol boxes were emitted for "HI" and "O".
  bool sawHi = false, sawO = false;
  for (const auto& w : job.recognition.words) {
   if (w.text == QLatin1String("HI")) {
    sawHi = true;
    QCOMPARE(w.symbols.size(), 2);
   }
   if (w.text == QLatin1String("O")) {
    sawO = true;
    QCOMPARE(w.symbols.size(), 1);
   }
  }
  QVERIFY2(sawHi && sawO, qPrintable(job.text));

  // Verify wire-protocol encoding & strict decoding round-trip succeeds!
  const putgd::TextResult textRes = toTextResult(job, jobOpts);
  putgd::textjob::Options protoOpts;
  protoOpts.words = true;
  protoOpts.candidates = true;
  protoOpts.languages = {QStringLiteral("eng")};
  const QByteArray encoded = putgd::textjob::encodeResult(textRes, protoOpts);
  putgd::TextResult decoded;
  const putgd::textjob::InputHeader hdr{canvas.width, canvas.height, canvas.width, canvas.width * 3};
  QVERIFY(putgd::textjob::decodeResult(encoded, hdr, protoOpts, decoded));
  QCOMPARE(decoded.text, textRes.text);
  QCOMPARE(decoded.engineVersion, textRes.engineVersion);

  // 2. Corrupt/truncated model file fails closed cleanly (never crashes).
  const QString corruptDir = dir.filePath(QStringLiteral("corrupt"));
  QVERIFY(testmodels::writeSyntheticModelDir(corruptDir));
  {
   QFile f(corruptDir + QStringLiteral("/det.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write("not-a-valid-onnx-protobuf");
  }
  PaddleOptions corruptOpts = opts;
  corruptOpts.modelDir = corruptDir;
  PaddleEngine corruptEngine(corruptOpts);
  QCOMPARE(recognizeImage(canvas.greyView(), jobOpts, &corruptEngine).error, QStringLiteral("engine_unavailable"));

  // 3. Valid ONNX model with wrong output tensor rank fails closed cleanly (for both det and rec).
  const QString badDetDir = dir.filePath(QStringLiteral("bad_det_rank"));
  QVERIFY(testmodels::writeSyntheticModelDir(badDetDir));
  {
   QFile f(badDetDir + QStringLiteral("/det.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write(testmodels::buildWrongRankOnnx());
  }
  PaddleOptions badDetOpts = opts;
  badDetOpts.modelDir = badDetDir;
  PaddleEngine badDetEngine(badDetOpts);
  QCOMPARE(recognizeImage(canvas.greyView(), jobOpts, &badDetEngine).error, QStringLiteral("engine_unavailable"));

  const QString badRecDir = dir.filePath(QStringLiteral("bad_rec_rank"));
  QVERIFY(testmodels::writeSyntheticModelDir(badRecDir));
  {
   QFile f(badRecDir + QStringLiteral("/rec.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write(testmodels::buildWrongRankOnnx());
  }
  PaddleOptions badRecOpts = opts;
  badRecOpts.modelDir = badRecDir;
  PaddleEngine badRecEngine(badRecOpts);
  QCOMPARE(recognizeImage(canvas.greyView(), jobOpts, &badRecEngine).error, QStringLiteral("engine_unavailable"));

  // 4. Dictionary/model class-count mismatch fails closed cleanly (S6), including
  //    on a completely blank image with zero detections (S13).
  const QString badDictDir = dir.filePath(QStringLiteral("bad_dict"));
  QVERIFY(testmodels::writeSyntheticModelDir(badDictDir));
  {
   QFile f(badDictDir + QStringLiteral("/ppocrv5_en_dict.txt"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write("H\nI\n"); // vocab.size() == 3, synthetic rec outputs 5 classes -> incompatible
  }
  PaddleOptions badDictOpts = opts;
  badDictOpts.modelDir = badDictDir;
  PaddleEngine badDictEngine(badDictOpts);
  QCOMPARE(recognizeImage(canvas.greyView(), jobOpts, &badDictEngine).error, QStringLiteral("engine_unavailable"));

  TestCanvas blankCanvas(160, 64, Rgb{255, 255, 255});
  JobOptions blankOpts;
  blankOpts.directories.clear();
  blankOpts.colour = blankCanvas.colourView();
  QCOMPARE(recognizeImage(blankCanvas.greyView(), blankOpts, &badDictEngine).error, QStringLiteral("engine_unavailable"));
  QCOMPARE(recognizeImage(blankCanvas.greyView(), blankOpts, &badRecEngine).error, QStringLiteral("engine_unavailable"));

  // Valid recognizer with an unsupported fixed input width must also fail closed
  // on a blank image (S16).
  const QString fixedWDir = dir.filePath(QStringLiteral("fixed_w_rec"));
  QVERIFY(testmodels::writeSyntheticModelDir(fixedWDir));
  {
   QFile f(fixedWDir + QStringLiteral("/rec.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   f.write(testmodels::buildSyntheticRecOnnx(128));
  }
  PaddleOptions fixedWOpts = opts;
  fixedWOpts.modelDir = fixedWDir;
  PaddleEngine fixedWEngine(fixedWOpts);
  QCOMPARE(recognizeImage(blankCanvas.greyView(), blankOpts, &fixedWEngine).error, QStringLiteral("engine_unavailable"));

  // Valid recognizer with matching static class count (5) and dynamic batch dim,
  // but invalid runtime batch size (2) must be caught by the blank-image probe (S17/S19).
  const QString badBatchDir = dir.filePath(QStringLiteral("bad_runtime_batch_rec"));
  QVERIFY(testmodels::writeSyntheticModelDir(badBatchDir));
  const QByteArray badBatchModel = testmodels::buildSyntheticRecOnnx(0, /*duplicateBatch=*/true);
  {
   QFile f(badBatchDir + QStringLiteral("/rec.onnx"));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   QCOMPARE(f.write(badBatchModel), badBatchModel.size());
  }
  // Confirm ORT session metadata itself passes static validation ([-1, -1, 5])
  // so rejection below proves the blank-image runtime probe executed.
  {
   const OrtApi* api = rt.api();
   QVERIFY(api != nullptr);
   OrtEnv* env = nullptr;
   OrtSessionOptions* so = nullptr;
   OrtSession* sess = nullptr;
   OrtTypeInfo* ti = nullptr;
   const OrtTensorTypeAndShapeInfo* tsi = nullptr;
   QVERIFY(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "s19-meta", &env) == nullptr && env);
   QVERIFY(api->CreateSessionOptions(&so) == nullptr && so);
   QVERIFY(api->CreateSessionFromArray(env, badBatchModel.constData(), size_t(badBatchModel.size()), so, &sess) == nullptr && sess);
   QVERIFY(api->SessionGetOutputTypeInfo(sess, 0, &ti) == nullptr && ti);
   QVERIFY(api->CastTypeInfoToTensorInfo(ti, &tsi) == nullptr && tsi);
   size_t outRank = 0;
   QVERIFY(api->GetDimensionsCount(tsi, &outRank) == nullptr);
   QCOMPARE(outRank, size_t(3));
   int64_t outDims[3] = {0, 0, 0};
   QVERIFY(api->GetDimensions(tsi, outDims, 3) == nullptr);
   QVERIFY2(outDims[0] < 0, qPrintable(QStringLiteral("expected dynamic batch dim, got %1").arg(outDims[0])));
   QVERIFY2(outDims[1] < 0, qPrintable(QStringLiteral("expected dynamic timestep dim, got %1").arg(outDims[1])));
   QCOMPARE(outDims[2], int64_t(5));
   api->ReleaseTypeInfo(ti);
   api->ReleaseSession(sess);
   api->ReleaseSessionOptions(so);
   api->ReleaseEnv(env);
  }
  PaddleOptions badBatchOpts = opts;
  badBatchOpts.modelDir = badBatchDir;
  PaddleEngine badBatchEngine(badBatchOpts);
  QCOMPARE(recognizeImage(blankCanvas.greyView(), blankOpts, &badBatchEngine).error, QStringLiteral("engine_unavailable"));

  // 4b. Downscaled screenshot reports actual detector resize scale rather than 1.0 (S14).
  {
   TestCanvas downscaled(1600, 800, Rgb{255, 255, 255});
   JobOptions dsOpts;
   dsOpts.directories.clear();
   dsOpts.colour = downscaled.colourView();
   const JobResult dsRes = recognizeImage(downscaled.greyView(), dsOpts, &engine);
   QVERIFY2(dsRes.error.isEmpty(), qPrintable(dsRes.error));
   // dbNetResizeSize(1600, 800, 768) == (768, 384) -> scale = 768 / 1600 = 0.48
   QVERIFY2(std::abs(dsRes.recognition.scale - 0.48) < 0.02,
            qPrintable(QStringLiteral("scale=%1").arg(dsRes.recognition.scale)));
  }

  // 5. Optional unsupported language in non-strict mode is reported in skipped (S5).
  {
   JobOptions mixedOpts = jobOpts;
   mixedOpts.languages = {QStringLiteral("eng"), QStringLiteral("rus")};
   mixedOpts.strictLanguages = false;
   const JobResult mixedRes = recognizeImage(canvas.greyView(), mixedOpts, &engine);
   QVERIFY2(mixedRes.error.isEmpty(), qPrintable(mixedRes.error));
   QCOMPARE(mixedRes.used, QStringList{QStringLiteral("eng")});
   QCOMPARE(mixedRes.skipped, QStringList{QStringLiteral("rus")});
  }

  // 6. Low-confidence words below recMinConfidence stay in Quick redact's unfiltered
  //    candidates while being excluded from copied text and selection words (S3).
  {
   PaddleOptions highFloorOpts = opts;
   highFloorOpts.recMinConfidence = 0.995f;
   PaddleEngine highFloorEngine(highFloorOpts);
   JobOptions noEmojiOpts = jobOpts;
   noEmojiOpts.emojiTemplates = nullptr;
   const JobResult floorJob = recognizeImage(canvas.greyView(), noEmojiOpts, &highFloorEngine);
   QVERIFY2(floorJob.error.isEmpty(), qPrintable(floorJob.error));
   const putgd::TextResult floorRes = toTextResult(floorJob, noEmojiOpts);
   QVERIFY2(floorRes.text.trimmed().isEmpty(), qPrintable(floorRes.text));
   QVERIFY(floorRes.words.isEmpty());
   QStringList candTexts;
   for (const auto& c : floorRes.candidates) candTexts.append(c.text);
   QVERIFY2(candTexts.contains(QStringLiteral("HI")) && candTexts.contains(QStringLiteral("O")),
            qPrintable(candTexts.join(QLatin1Char(','))));
  }

  // 7. Exceeding detMaxBoxes sets truncated=true (S4).
  {
   TestCanvas multi(320, 180, Rgb{255, 255, 255});
   multi.fillRect(QRect(20, 20, 48, 20), darkRed);
   multi.fillRect(QRect(20, 80, 48, 20), darkGreen);
   multi.fillRect(QRect(20, 140, 48, 20), black);
   JobOptions multiJobOpts;
   multiJobOpts.directories.clear();
   multiJobOpts.colour = multi.colourView();

   PaddleOptions cappedOpts = opts;
   cappedOpts.detMaxBoxes = 1;
   PaddleEngine cappedEngine(cappedOpts);
   const JobResult cappedRes = recognizeImage(multi.greyView(), multiJobOpts, &cappedEngine);
   QVERIFY2(cappedRes.error.isEmpty(), qPrintable(cappedRes.error));
   QVERIFY(cappedRes.truncated);

   PaddleOptions uncappedOpts = opts;
   uncappedOpts.detMaxBoxes = 10;
   PaddleEngine uncappedEngine(uncappedOpts);
   const JobResult uncappedRes = recognizeImage(multi.greyView(), multiJobOpts, &uncappedEngine);
   QVERIFY2(uncappedRes.error.isEmpty(), qPrintable(uncappedRes.error));
   QVERIFY(!uncappedRes.truncated);
  }

  // 8. Continuous line crossing a horizontal tile boundary stitches into one crop
  //    without duplicating overlap text or dropping a fragment (S2).
  {
   TestCanvas wide(384, 128, Rgb{255, 255, 255});
   // Tile split at x ~ [0..224] and [160..384] (overlap 64 px).
   // Draw one continuous line spanning x=[100..280] right across the seam:
   // H([100..159]), I([160..199]), ' '([200..239]), O([240..280]).
   wide.fillRect(QRect(100, 48, 60, 24), darkRed);
   wide.fillRect(QRect(160, 48, 40, 24), darkGreen);
   wide.fillRect(QRect(200, 48, 40, 24), darkBlue);
   wide.fillRect(QRect(240, 48, 40, 24), black);

   PaddleOptions tiledOpts = opts;
   tiledOpts.tileTriggerEdge = 256;
   tiledOpts.tileMaxSide = 256;
   tiledOpts.tileOverlap = 64;
   PaddleEngine tiledEngine(tiledOpts);
   JobOptions tiledJobOpts;
   tiledJobOpts.directories.clear();
   tiledJobOpts.words = true;
   tiledJobOpts.colour = wide.colourView();
   const JobResult tiledRes = recognizeImage(wide.greyView(), tiledJobOpts, &tiledEngine);
   QVERIFY2(tiledRes.error.isEmpty(), qPrintable(tiledRes.error));
   QVERIFY(tiledRes.recognition.banded);
   QCOMPARE(tiledRes.text.trimmed(), QStringLiteral("HI O"));
  }

  // 9. Decoded code quads are masked during preprocessing in both det and rec so
  //    neighboring text on the same row stays readable while the code disappears (S8).
  {
   TestCanvas withCode(320, 128, Rgb{255, 255, 255});
   // Text on the left: "HI"
   withCode.fillRect(QRect(20, 44, 20, 24), darkRed);
   withCode.fillRect(QRect(40, 44, 20, 24), darkGreen);
   // Synthetic QR block on the right of the same row (black -> would read "O" if unmasked).
   withCode.fillRect(QRect(140, 36, 48, 48), black);

   JobOptions codeJobOpts;
   codeJobOpts.directories.clear();
   codeJobOpts.colour = withCode.colourView();
   const Profile prof = measure(withCode.greyView(), {});
   const QList<Quad> codeQuads{{QPoint(140, 36), QPoint(187, 36), QPoint(187, 83), QPoint(140, 83)}};
   const QList<Quad> noQuads;

   BackendInput unmaskedIn{withCode.greyView(), &codeJobOpts, &noQuads, &prof, std::chrono::steady_clock::now(), {}};
   const BackendOutput unmaskedOut = engine.recognize(unmaskedIn);
   QVERIFY2(unmaskedOut.error.isEmpty(), qPrintable(unmaskedOut.error));
   QStringList unmaskedTexts;
   for (const auto& w : unmaskedOut.recognition.words) unmaskedTexts.append(w.text);
   QVERIFY2(unmaskedTexts.contains(QStringLiteral("HI")) && unmaskedTexts.contains(QStringLiteral("O")),
            qPrintable(unmaskedTexts.join(QLatin1Char(','))));

   BackendInput maskedIn{withCode.greyView(), &codeJobOpts, &codeQuads, &prof, std::chrono::steady_clock::now(), {}};
   const BackendOutput maskedOut = engine.recognize(maskedIn);
   QVERIFY2(maskedOut.error.isEmpty(), qPrintable(maskedOut.error));
   QStringList maskedTexts;
   for (const auto& w : maskedOut.recognition.words) maskedTexts.append(w.text);
   QVERIFY2(maskedTexts.contains(QStringLiteral("HI")), qPrintable(maskedTexts.join(QLatin1Char(','))));
   QVERIFY2(!maskedTexts.contains(QStringLiteral("O")), qPrintable(maskedTexts.join(QLatin1Char(','))));
  }

  // Sol S1: requirePinnedManifest verifies the exact bytes handed to inference,
  // rejects same-size corruption, and ignores alternative `.ort` files in the directory.
  {
   const auto pinFor = [&](const QString& name) -> PinnedModelFile {
    QFile f(QDir(modelDir).filePath(name));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray bytes = f.readAll();
    return {name, bytes.size(), QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())};
   };
   // Plant an unexpected det.ort alongside det.onnx: pinned mode must ignore it and use det.onnx.
   {
    QFile rogue(QDir(modelDir).filePath(QStringLiteral("det.ort")));
    QVERIFY(rogue.open(QIODevice::WriteOnly));
    rogue.write("not-an-ort-model");
   }
   PaddleOptions pinnedOpts = opts;
   pinnedOpts.requirePinnedManifest = true;
   pinnedOpts.expectedDet = pinFor(QStringLiteral("det.onnx"));
   pinnedOpts.expectedRec = pinFor(QStringLiteral("rec.onnx"));
   pinnedOpts.expectedDict = pinFor(QStringLiteral("ppocrv5_en_dict.txt"));
   PaddleEngine pinnedEngine(pinnedOpts);
   const JobResult pinOk = recognizeImage(canvas.greyView(), jobOpts, &pinnedEngine);
   QVERIFY2(pinOk.error.isEmpty(), qPrintable(pinOk.error));
   QVERIFY2(pinOk.text.contains(QStringLiteral("HI")), qPrintable(pinOk.text));

   // Same-size corruption (flip one byte in expectedDet digest) must fail closed.
   PaddleOptions badPin = pinnedOpts;
   badPin.expectedDet.sha256[0] = (badPin.expectedDet.sha256[0] == QLatin1Char('0')) ? QLatin1Char('1') : QLatin1Char('0');
   PaddleEngine tamperedEngine(badPin);
   const JobResult pinFail = recognizeImage(canvas.greyView(), jobOpts, &tamperedEngine);
   QCOMPARE(pinFail.error, QStringLiteral("engine_unavailable"));
   QVERIFY(QFile::remove(QDir(modelDir).filePath(QStringLiteral("det.ort"))));
  }

  // Turbo upgrades: SHARED_SESSION LPT multi-worker rec + preWarm() + preloadRec +
  // repeated recognize() calls produce identical deterministic results to 1x1.
  {
   TestCanvas multiCanvas(480, 180, Rgb{255, 255, 255});
   for (int row = 0; row < 4; ++row) {
    const int y = 16 + row * 38;
    multiCanvas.fillRect(QRect(20, y, 16, 20), darkRed);
    multiCanvas.fillRect(QRect(36, y, 16, 20), darkGreen);
    multiCanvas.fillRect(QRect(52, y, 16, 20), darkBlue);
    multiCanvas.fillRect(QRect(68, y, 16, 20), black);
   }
   JobOptions multiJobOpts = jobOpts;
   multiJobOpts.colour = multiCanvas.colourView();
   multiJobOpts.emojiTemplates = nullptr;

   PaddleOptions singleOpts = opts;
   singleOpts.intraOpThreads = 1;
   singleOpts.preloadRec = false;
   PaddleEngine singleEngine(singleOpts);
   const JobResult singleRes = recognizeImage(multiCanvas.greyView(), multiJobOpts, &singleEngine);
   QVERIFY2(singleRes.error.isEmpty(), qPrintable(singleRes.error));

   PaddleOptions sharedOpts = opts;
   sharedOpts.intraOpThreads = 4;
   sharedOpts.preloadRec = true;
   PaddleEngine sharedEngine(sharedOpts);
   sharedEngine.preWarm();
   const JobResult sharedRes1 = recognizeImage(multiCanvas.greyView(), multiJobOpts, &sharedEngine);
   QVERIFY2(sharedRes1.error.isEmpty(), qPrintable(sharedRes1.error));
   QCOMPARE(sharedRes1.text, singleRes.text);
   QCOMPARE(sharedRes1.recognition.words.size(), singleRes.recognition.words.size());
   for (qsizetype i = 0; i < singleRes.recognition.words.size(); ++i) {
    QCOMPARE(sharedRes1.recognition.words[i].text, singleRes.recognition.words[i].text);
    QCOMPARE(sharedRes1.recognition.words[i].rect, singleRes.recognition.words[i].rect);
   }
   // Second recognize() on the same PaddleEngine after preWarm() was consumed also succeeds identically.
   const JobResult sharedRes2 = recognizeImage(multiCanvas.greyView(), multiJobOpts, &sharedEngine);
   QVERIFY2(sharedRes2.error.isEmpty(), qPrintable(sharedRes2.error));
   QCOMPARE(sharedRes2.text, singleRes.text);

   // Covered multilingual languages (chi_sim, deu) succeed and appear in used;
   // uncovered scripts (rus) are skipped when mixed with a covered language.
   JobOptions multiLangOpts = multiJobOpts;
   multiLangOpts.languages = {QStringLiteral("chi_sim"), QStringLiteral("deu"), QStringLiteral("rus")};
   multiLangOpts.strictLanguages = false;
   const JobResult multiLangRes = recognizeImage(multiCanvas.greyView(), multiLangOpts, &sharedEngine);
   QVERIFY2(multiLangRes.error.isEmpty(), qPrintable(multiLangRes.error));
   QCOMPARE(multiLangRes.used, QStringList({QStringLiteral("chi_sim"), QStringLiteral("deu")}));
   QCOMPARE(multiLangRes.skipped, QStringList({QStringLiteral("rus")}));

   // Sol Round 1 #2 & #3: Cooperative cancellation & deadline enforcement on
   // preWarm(), rec preload, single-worker rec, and LPT worker pool.
   {
    PaddleOptions cancelOpts = sharedOpts;
    cancelOpts.preloadRec = true;
    PaddleEngine expiredEngine(cancelOpts);
    expiredEngine.preWarm();
    JobOptions expiredJob = multiJobOpts;
    expiredJob.budgetMs = 1;
    // Start clock 5 seconds in the past so budget is already expired on entry.
    BackendInput expiredIn;
    expiredIn.image = multiCanvas.greyView();
    expiredIn.options = &expiredJob;
    expiredIn.startedAt = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    const BackendOutput expiredOut = expiredEngine.recognize(expiredIn);
    QVERIFY2(expiredOut.error.isEmpty(), qPrintable(expiredOut.error));
    QVERIFY(expiredOut.truncated);
   }
   // Sol Round 2 #1 & #5, Round 3 #4: Deterministic in-flight cancellation at
   // initialization (preWarm + recPreload) and inference (det RunOptions)
   // boundaries, plus injected CreateRunOptions allocation failure.
   const auto waitUntil = [](auto&& pred, int maxMs = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
    while (!pred() && std::chrono::steady_clock::now() < deadline) {
     std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return pred();
   };

   // 1. Mid-preWarm() cancellation: watchdog fires DURING joinWarm() while
   //    prepareWarmState() is paused before detSession creation.
   {
    std::atomic<bool> warmEntered{false};
    std::atomic<bool> warmSawCancel{false};
    PaddleOptions::TestHooks hooks;
    hooks.onWarmBeforeDetSession = [&](const std::atomic<bool>* cancel) {
     warmEntered.store(true, std::memory_order_release);
     const bool cancelled = waitUntil([&] { return cancel && cancel->load(std::memory_order_acquire); });
     warmSawCancel.store(cancelled, std::memory_order_release);
    };
    PaddleOptions warmCancelOpts = sharedOpts;
    warmCancelOpts.testHooks = &hooks;
    PaddleEngine warmCancelEngine(warmCancelOpts);
    warmCancelEngine.preWarm();
    QVERIFY2(waitUntil([&] { return warmEntered.load(std::memory_order_acquire); }),
             "preWarm() did not reach onWarmBeforeDetSession");
    JobOptions tightJob = multiJobOpts;
    tightJob.budgetMs = 30;
    BackendInput liveIn;
    liveIn.image = multiCanvas.greyView();
    liveIn.options = &tightJob;
    liveIn.startedAt = std::chrono::steady_clock::now();
    const BackendOutput liveOut = warmCancelEngine.recognize(liveIn);
    QVERIFY2(warmSawCancel.load(std::memory_order_acquire),
             "DeadlineWatchdog must signal warmCancel_ while joining preWarm()");
    QVERIFY2(liveOut.error.isEmpty(), qPrintable(liveOut.error));
    QVERIFY(liveOut.truncated);
   }

   // 2. Mid-recPreload cancellation: preWarm finishes BEFORE the budget starts,
   //    then det runs (~2 ms), recJoinWatch spawns its asynchronous timer thread
   //    with cancelRecPreload still false (distinguishing async cancellation from
   //    synchronous expiry), and the async watchdog signals cancelRecPreload
   //    during recPreloadThread.join() (Sol Round 4 #2, Round 5).
   {
    std::atomic<bool> warmDone{false};
    std::atomic<bool> recJoinArmed{false};
    std::atomic<bool> recJoinAsyncTimer{false};
    std::atomic<bool> recCancelFalseAtArm{false};
    std::atomic<bool> recEntered{false};
    std::atomic<bool> recSawCancelAfterArm{false};
    PaddleOptions::TestHooks hooks;
    hooks.onWarmDone = [&] { warmDone.store(true, std::memory_order_release); };
    hooks.onRecJoinWatchdogArmed = [&](bool asyncTimerActive, bool cancelAlreadySet) {
     recJoinAsyncTimer.store(asyncTimerActive, std::memory_order_release);
     recCancelFalseAtArm.store(!cancelAlreadySet, std::memory_order_release);
     recJoinArmed.store(true, std::memory_order_release);
    };
    hooks.onRecPreloadBeforeSession = [&](const std::atomic<bool>* cancel) {
     recEntered.store(true, std::memory_order_release);
     const bool cancelled = waitUntil([&] {
      return recJoinArmed.load(std::memory_order_acquire) &&
             cancel && cancel->load(std::memory_order_acquire);
     });
     recSawCancelAfterArm.store(cancelled, std::memory_order_release);
    };
    PaddleOptions recCancelOpts = sharedOpts;
    recCancelOpts.preloadRec = true;
    recCancelOpts.testHooks = &hooks;
    PaddleEngine recCancelEngine(recCancelOpts);
    recCancelEngine.preWarm();
    QVERIFY2(waitUntil([&] { return warmDone.load(std::memory_order_acquire); }),
             "preWarm() did not finish before recPreload test");
    JobOptions tightRecJob = multiJobOpts;
    tightRecJob.budgetMs = 300; // Warm is done; det takes ~2 ms, so recJoinWatch arms asynchronously with ~290 ms margin.
    BackendInput recIn;
    recIn.image = multiCanvas.greyView();
    recIn.options = &tightRecJob;
    recIn.startedAt = std::chrono::steady_clock::now();
    const BackendOutput recOut = recCancelEngine.recognize(recIn);
    QVERIFY2(recEntered.load(std::memory_order_acquire),
             "recPreload did not reach onRecPreloadBeforeSession");
    QVERIFY2(recJoinArmed.load(std::memory_order_acquire),
             "budget expired before recJoinWatch was installed");
    QVERIFY2(recJoinAsyncTimer.load(std::memory_order_acquire),
             "recJoinWatch expired synchronously instead of running its async timer thread");
    QVERIFY2(recCancelFalseAtArm.load(std::memory_order_acquire),
             "cancelRecPreload was already set before recJoinWatch fired asynchronously");
    QVERIFY2(recSawCancelAfterArm.load(std::memory_order_acquire),
             "recJoinWatch did not signal cancelRecPreload after arming");
    QVERIFY2(recOut.error.isEmpty(), qPrintable(recOut.error));
    QVERIFY(recOut.truncated);
   }

   // 3. Mid-inference cancellation: preWarm finishes BEFORE the budget starts;
   //    onBeforeDetRun waits until RunOptionsSetTerminate actually succeeds
   //    (onDetRunTerminated(true)), and onDetRunResult independently verifies
   //    that ORT api->Run() itself returned failure due to termination (Sol Round 4 #2).
   {
    std::atomic<bool> warmDone{false};
    std::atomic<bool> detHookEntered{false};
    std::atomic<bool> detTerminatedOk{false};
    std::atomic<bool> detRunObserved{false};
    std::atomic<bool> detRunSucceeded{true};
    PaddleOptions::TestHooks hooks;
    hooks.onWarmDone = [&] { warmDone.store(true, std::memory_order_release); };
    hooks.onDetRunTerminated = [&](bool ok) { detTerminatedOk.store(ok, std::memory_order_release); };
    hooks.onBeforeDetRun = [&](const std::atomic<bool>* /*timedOut*/) {
     detHookEntered.store(true, std::memory_order_release);
     (void)waitUntil([&] { return detTerminatedOk.load(std::memory_order_acquire); });
    };
    hooks.onDetRunResult = [&](bool ok) {
     detRunSucceeded.store(ok, std::memory_order_release);
     detRunObserved.store(true, std::memory_order_release);
    };
    PaddleOptions runBudgetOpts = sharedOpts;
    runBudgetOpts.preloadRec = false;
    runBudgetOpts.testHooks = &hooks;
    PaddleEngine runEngine(runBudgetOpts);
    runEngine.preWarm();
    QVERIFY2(waitUntil([&] { return warmDone.load(std::memory_order_acquire); }),
             "preWarm() did not finish before det termination test");
    JobOptions tightRunJob = multiJobOpts;
    tightRunJob.budgetMs = 60; // Warm is already done; detWatch fires cleanly inside onBeforeDetRun.
    BackendInput runIn;
    runIn.image = multiCanvas.greyView();
    runIn.options = &tightRunJob;
    runIn.startedAt = std::chrono::steady_clock::now();
    const BackendOutput runOut = runEngine.recognize(runIn);
    QVERIFY2(detHookEntered.load(std::memory_order_acquire),
             "recognize() did not reach det Run() boundary");
    QVERIFY2(detTerminatedOk.load(std::memory_order_acquire),
             "DeadlineWatchdog must call RunOptionsSetTerminate and succeed");
    QVERIFY2(detRunObserved.load(std::memory_order_acquire),
             "det api->Run() was not executed");
    QVERIFY2(!detRunSucceeded.load(std::memory_order_acquire),
             "ORT api->Run() must fail when RunOptionsSetTerminate was invoked");
    QVERIFY2(runOut.error.isEmpty(), qPrintable(runOut.error));
    QVERIFY(runOut.truncated);
   }

   // 4. CreateRunOptions allocation failure must fail closed with engine_unavailable.
   {
    PaddleOptions::TestHooks hooks;
    hooks.failRunOptionsCreate = true;
    PaddleOptions failRunOpts = sharedOpts;
    failRunOpts.preloadRec = false;
    failRunOpts.testHooks = &hooks;
    PaddleEngine failRunEngine(failRunOpts);
    JobOptions normalJob = multiJobOpts;
    normalJob.budgetMs = 5000;
    BackendInput failIn;
    failIn.image = multiCanvas.greyView();
    failIn.options = &normalJob;
    failIn.startedAt = std::chrono::steady_clock::now();
    const BackendOutput failOut = failRunEngine.recognize(failIn);
    QCOMPARE(failOut.error, QStringLiteral("engine_unavailable"));
    QVERIFY(!failOut.truncated);
   }
   // Preload with broken rec model during valid det fails closed cleanly (never hangs/terminates).
   {
    const QString brokenRecDir = dir.filePath(QStringLiteral("broken-rec-preload"));
    QVERIFY(QDir().mkpath(brokenRecDir));
    QVERIFY(QFile::copy(sharedOpts.modelDir + "/det.onnx", brokenRecDir + "/det.onnx"));
    QVERIFY(QFile::copy(sharedOpts.modelDir + "/ppocrv5_en_dict.txt", brokenRecDir + "/ppocrv5_en_dict.txt"));
    {
     QFile badRec(brokenRecDir + "/rec.onnx");
     QVERIFY(badRec.open(QIODevice::WriteOnly));
     badRec.write("corrupt-rec-onnx-bytes");
    }
    PaddleOptions badRecOpts = sharedOpts;
    badRecOpts.modelDir = brokenRecDir;
    badRecOpts.preloadRec = true;
    PaddleEngine badRecEngine(badRecOpts);
    const JobResult badRecRes = recognizeImage(multiCanvas.greyView(), multiJobOpts, &badRecEngine);
    QCOMPARE(badRecRes.error, QStringLiteral("engine_unavailable"));
   }
   // Preload size restriction applies to single-tile jobs too when sharedRecMaxModelBytes == 0 (#8).
   {
    PaddleOptions noSharedOpts = sharedOpts;
    noSharedOpts.sharedRecMaxModelBytes = 0;
    noSharedOpts.preloadRec = true;
    PaddleEngine noSharedEngine(noSharedOpts);
    const JobResult noSharedRes = recognizeImage(multiCanvas.greyView(), multiJobOpts, &noSharedEngine);
    QVERIFY2(noSharedRes.error.isEmpty(), qPrintable(noSharedRes.error));
    QCOMPARE(noSharedRes.text, singleRes.text);
   }
  }
 }

 void yamlDictionaryAndVectorizedCtcEdgeCases() {
  // YAML character_dict parser handles single/double quotes, escaped quotes,
  // comments, unrelated sections, inline comments, and preserves U+3000 ideographic space.
  const QByteArray yml =
      "Global:\n"
      "  model_name: PP-OCRv6_tiny_rec\n"
      "PreProcess:\n"
      "  transform_ops:\n"
      "  - KeepKeys:\n"
      "      keep_keys:\n"
      "      - image\n"
      "PostProcess:\n"
      "  name: CTCLabelDecode\n"
      "  character_dict:\n"
      "  - '!'\n"
      "  - '\"'\n"
      "  - ''''\n"
      "  - \\\n"
      "  - A # trailing comment\n"
      "  - '#'\n"
      "  - \xe3\x80\x80\n"
      "  - \xe4\xb8\xad\n"
      "  - \"\\t\"\n"
      "OtherSection:\n"
      "  - ignored\n";
  const QStringList vocab = paddle::parseDictionaryYaml(yml);
  QCOMPARE(vocab.size(), 10);
  QCOMPARE(vocab[0], QString());
  QCOMPARE(vocab[1], QStringLiteral("!"));
  QCOMPARE(vocab[2], QStringLiteral("\""));
  QCOMPARE(vocab[3], QStringLiteral("'"));
  QCOMPARE(vocab[4], QStringLiteral("\\"));
  QCOMPARE(vocab[5], QStringLiteral("A"));
  QCOMPARE(vocab[6], QStringLiteral("#"));
  QCOMPARE(vocab[7], QString::fromUtf8("\xe3\x80\x80"));
  QCOMPARE(vocab[8], QString::fromUtf8("\xe4\xb8\xad"));
  QCOMPARE(vocab[9], QStringLiteral("\t"));

  // Sol Round 1 #7: Strict YAML parser fails closed on malformed syntax,
  // unexpected lines, unclosed quotes, unsupported escapes, empty entries,
  // and oversized dictionaries instead of silently shifting class indices.
  for (const QByteArray& badYaml : QList<QByteArray>{
           // Unexpected non-sequence line inside character_dict
           "PostProcess:\n  character_dict:\n  - a\n    stray_key: 1\n  - b\n",
           // Unclosed single quote
           "PostProcess:\n  character_dict:\n  - 'a\n",
           // Unclosed double quote
           "PostProcess:\n  character_dict:\n  - \"a\n",
           // Stray text after closing quote
           "PostProcess:\n  character_dict:\n  - 'a' junk\n",
           // Unsupported escape in double quotes
           "PostProcess:\n  character_dict:\n  - \"\\q\"\n",
           // Empty entry (with single or extra ASCII separator whitespace, Sol Round 3 #3)
           "PostProcess:\n  character_dict:\n  - \"\"\n",
           "PostProcess:\n  character_dict:\n  -  \"\"\n",
           "PostProcess:\n  character_dict:\n  -  ''\n",
           // Bare `-`, `-\t`, and comment-only sequence entries (Sol Round 2 #4, Round 3 #3)
           "PostProcess:\n  character_dict:\n  - a\n  -\n  - b\n",
           "PostProcess:\n  character_dict:\n  - a\n  -\t\n  - b\n",
           "PostProcess:\n  character_dict:\n  - a\n  - # comment\n  - b\n",
           "PostProcess:\n  character_dict:\n  - a\n  -  # comment\n  - b\n",
           // Missing character_dict section
           "PostProcess:\n  name: CTCLabelDecode\n",
       }) {
   QVERIFY2(paddle::parseDictionaryYaml(badYaml).isEmpty(), badYaml.constData());
  }
  // Extra ASCII whitespace before a valid quoted space still preserves the literal space.
  {
   const QStringList spaced = paddle::parseDictionaryYaml("PostProcess:\n  character_dict:\n  -  ' '\n  -  \"A\"\n");
   QCOMPARE(spaced.size(), 3);
   QCOMPARE(spaced[1], QStringLiteral(" "));
   QCOMPARE(spaced[2], QStringLiteral("A"));
  }

  // Sol Round 1 #10: Exact equivalence test between reference scalar CTC
  // decoder and vectorized decodeCtcGreedy() across 6,906 classes — comparing
  // emitted token strings, timestep spans, AND confidence scores (including
  // probability rows, raw-logit softmax rows, exact ties, NaN, +/-Inf, repeats).
  constexpr int kClasses = 6906;
  QStringList bigVocab;
  bigVocab.reserve(kClasses - 1);
  bigVocab.append(QString());
  for (int i = 1; i < kClasses - 1; ++i) bigVocab.append(QStringLiteral("c%1").arg(i));

  const auto decodeCtcScalarRef = [&](const float* output, int timesteps, int numClasses) -> QList<PaddleCtcToken> {
   QList<PaddleCtcToken> tokens;
   const bool autoSpace = (numClasses == bigVocab.size() + 1);
   const int spaceClass = autoSpace ? int(bigVocab.size()) : -1;
   int prevClass = -1;
   for (int t = 0; t < timesteps; ++t) {
    const float* row = output + size_t(t) * size_t(numClasses);
    int bestClass = 0;
    float bestVal = -std::numeric_limits<float>::infinity();
    bool anyFinite = false;
    float minVal = std::numeric_limits<float>::infinity();
    for (int c = 0; c < numClasses; ++c) {
     const float v = row[c];
     if (!std::isfinite(v)) continue;
     if (!anyFinite || v > bestVal) {
      bestVal = v;
      bestClass = c;
      anyFinite = true;
     }
     if (v < minVal) minVal = v;
    }
    if (!anyFinite) {
     prevClass = 0;
     continue;
    }
    float prob = bestVal;
    if (minVal < -1e-3f || bestVal > 1.001f) {
     double sumExp = 0.0;
     for (int c = 0; c < numClasses; ++c) {
      if (std::isfinite(row[c])) sumExp += std::exp(double(row[c]) - double(bestVal));
     }
     prob = sumExp > 0.0 ? float(1.0 / sumExp) : 0.0f;
    } else {
     prob = std::clamp(prob, 0.0f, 1.0f);
    }
    if (bestClass == 0) {
     prevClass = 0;
     continue;
    }
    if (bestClass == prevClass) {
     if (!tokens.isEmpty()) {
      tokens.last().endStep = t + 1;
      tokens.last().confidence = std::max(tokens.last().confidence, prob);
     }
     continue;
    }
    prevClass = bestClass;
    QString piece;
    if (bestClass == spaceClass) piece = QStringLiteral(" ");
    else if (bestClass > 0 && bestClass < bigVocab.size()) piece = bigVocab[bestClass];
    if (!piece.isEmpty()) tokens.append({piece, prob, t, t + 1});
   }
   return tokens;
  };

  // Edge-case matrix + randomized probability and raw-logit rows.
  constexpr int kSteps = 18;
  std::vector<float> logits(size_t(kSteps) * size_t(kClasses), 0.0f);
  const auto rowAt = [&](int t) -> float* { return logits.data() + size_t(t) * size_t(kClasses); };
  // t=0: blank wins (probabilities)
  rowAt(0)[0] = 0.95f;
  // t=1: tie -> lowest class (1234) wins
  rowAt(1)[1234] = 0.88f;
  rowAt(1)[5678] = 0.88f;
  // t=2: repeated class 1234 merges endStep and takes max confidence
  rowAt(2)[1234] = 0.94f;
  // t=3: NaN at c=0 -> scalar fallback picks finite class 42
  rowAt(3)[0] = std::numeric_limits<float>::quiet_NaN();
  rowAt(3)[42] = 0.77f;
  // t=4: NaN at c>0 ignored -> finite class 6905 (auto space) wins
  rowAt(4)[10] = std::numeric_limits<float>::quiet_NaN();
  rowAt(4)[6905] = 0.91f;
  // t=5: +/-Inf ignored -> finite class 7 wins
  rowAt(5)[3] = std::numeric_limits<float>::infinity();
  rowAt(5)[4] = -std::numeric_limits<float>::infinity();
  rowAt(5)[7] = 0.82f;
  // t=6: all NaN -> treated as blank
  std::fill(rowAt(6), rowAt(6) + kClasses, std::numeric_limits<float>::quiet_NaN());
  // t=7: all -Inf -> treated as blank
  std::fill(rowAt(7), rowAt(7) + kClasses, -std::numeric_limits<float>::infinity());
  // t=8..17: deterministic pseudo-random raw logits (negative & > 1.0 -> softmax path)
  uint32_t rng = 0xC0FFEE42u;
  const auto nextFloat = [&]() {
   rng = rng * 1664525u + 1013904223u;
   return float(int32_t(rng >> 8) % 2000 - 1000) * 0.004f; // [-4.0, +4.0]
  };
  for (int t = 8; t < kSteps; ++t) {
   for (int c = 0; c < kClasses; ++c) rowAt(t)[c] = nextFloat();
   // Inject an explicit peak (and occasional repeat or NaN)
   const int peak = (t == 10) ? 777 : (t == 11) ? 777 : int((rng >> 4) % uint32_t(kClasses));
   rowAt(t)[peak] = 6.5f;
   if (t == 12) rowAt(t)[17] = std::numeric_limits<float>::quiet_NaN();
  }

  const auto decoded = paddle::decodeCtcGreedy(logits.data(), kSteps, kClasses, bigVocab);
  const auto expected = decodeCtcScalarRef(logits.data(), kSteps, kClasses);
  QCOMPARE(decoded.size(), expected.size());
  QVERIFY(decoded.size() >= 6);
  for (qsizetype i = 0; i < expected.size(); ++i) {
   QCOMPARE(decoded[i].text, expected[i].text);
   QCOMPARE(decoded[i].startStep, expected[i].startStep);
   QCOMPARE(decoded[i].endStep, expected[i].endStep);
   QVERIFY2(std::abs(decoded[i].confidence - expected[i].confidence) <= 1e-5f,
            qPrintable(QStringLiteral("token %1 conf=%2 expected=%3").arg(i).arg(decoded[i].confidence).arg(expected[i].confidence)));
  }
 }
};

QTEST_APPLESS_MAIN(PaddleEngineTests)
#include "test_paddle_engine.moc"
