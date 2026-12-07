// Engine-agnostic recognition seam and ONNX Runtime dlopen loader tests (#2364).
// Verifies that injecting a fake RecognitionBackend drives the full post-engine
// pipeline (emoji placement, URL/unspaced joining, CopyFilter, copiedText,
// toTextResult, TextLayer and QuickRedact) without invoking Tesseract, and that
// OrtRuntime discovers private/system/versioned libraries safely.
#include "editor/QuickRedact.h"
#include "editor/TextLayer.h"
#include "ocr/OrtLoader.h"
#include "ocr/RecognitionBackend.h"
#include "ocr/Recognize.h"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <functional>

using namespace putgd::ocr;
namespace {

struct Rgb { int r = 255, g = 255, b = 255; };
struct Canvas {
 int width = 0, height = 0;
 QByteArray grey;
 QByteArray rgb;
 Canvas(int w, int h, Rgb bg) : width(w), height(h), grey(w * h, char(255)), rgb(w * h * 3, '\0') {
  for (int i = 0; i < w * h; ++i) {
   rgb[3 * i] = char(bg.r);
   rgb[3 * i + 1] = char(bg.g);
   rgb[3 * i + 2] = char(bg.b);
  }
 }
 // Draw dark ink inside a text box so CopyFilter's contrast check keeps it.
 void drawInk(const QRect& r) {
  for (int y = r.top(); y <= r.bottom(); ++y) {
   if (y < 0 || y >= height) continue;
   for (int x = r.left(); x <= r.right(); ++x) {
    if (x < 0 || x >= width) continue;
    if ((x + y) % 2 == 0) {
     grey[y * width + x] = char(15);
     rgb[3 * (y * width + x)] = char(15);
     rgb[3 * (y * width + x) + 1] = char(15);
     rgb[3 * (y * width + x) + 2] = char(15);
    }
   }
  }
 }
 void drawEmoji(const EmojiTemplates& t, int index, const QRect& at) {
  const int side = t.side();
  const uint8_t* p = t.pixels(index);
  for (int y = 0; y < at.height(); ++y) {
   for (int x = 0; x < at.width(); ++x) {
    const uint8_t* q = p + 4 * ((y * side / at.height()) * side + x * side / at.width());
    char* o = rgb.data() + 3 * ((at.y() + y) * width + at.x() + x);
    for (int c = 0; c < 3; ++c) o[c] = char(q[c] + (255 - q[3]) * uchar(o[c]) / 255);
    grey[(at.y() + y) * width + at.x() + x] = char((uchar(o[0]) * 77 + uchar(o[1]) * 150 + uchar(o[2]) * 29) >> 8);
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

Word makeWord(const QString& text, const QRect& rect, float conf, int line, int lineHeight = 20) {
 Word w;
 w.text = text;
 w.rect = rect;
 w.confidence = conf;
 w.line = line;
 w.lineHeight = lineHeight;
 return w;
}

class FakeBackend final : public RecognitionBackend {
public:
 bool warmStarted = false;
 bool recognized = false;
 std::function<BackendOutput(const BackendInput&)> fn;

 QString name() const override { return QStringLiteral("fake"); }
 void warmStart(const JobOptions&, std::chrono::steady_clock::time_point) override { warmStarted = true; }
 BackendOutput recognize(const BackendInput& input) override {
  recognized = true;
  return fn(input);
 }
};

} // namespace

class OcrSeam final : public QObject {
 Q_OBJECT
private slots:
 void fakeBackendDrivesFullPipelineWithoutTesseract() {
  const auto& templates = EmojiTemplates::builtIn();
  const int heart = findEmojiIndex(templates, QString::fromUtf8("\u2764\ufe0f"));
  QVERIFY(heart >= 0);

  Canvas canvas(640, 260, Rgb{255, 255, 255});
  // Line 0: "IW this" with heart emoji drawn over the 'W' box.
  canvas.drawInk(QRect(20, 14, 8, 16));
  canvas.drawEmoji(templates, heart, QRect(40, 12, 22, 20));
  canvas.drawInk(QRect(70, 14, 40, 16));
  // Line 1: split URL tokens "https://" + "put.gd/demo"
  canvas.drawInk(QRect(20, 52, 76, 16));
  canvas.drawInk(QRect(98, 52, 110, 16));
  // Line 2: unspaced CJK "新浪" + "网"
  canvas.drawInk(QRect(20, 92, 36, 18));
  canvas.drawInk(QRect(58, 92, 18, 18));
  // Line 3: synthetic email for Quick Redact
  canvas.drawInk(QRect(20, 132, 180, 16));
  // Line 4: synthetic token for Quick Redact
  canvas.drawInk(QRect(20, 172, 340, 16));

  // Runtime-built synthetic token so secret scanners never see a literal prefix+body in source.
  const QString syntheticToken = QStringLiteral("ghp_") + QStringLiteral("a1B2c3D4e5F6").repeated(3);

  FakeBackend backend;
  backend.fn = [&syntheticToken](const BackendInput& in) {
   BackendOutput out;
   out.engineVersion = QStringLiteral("fake-paddle 1.0");
   out.used = {QStringLiteral("eng")};
   out.recognition.scale = 1.0;
   out.recognition.bands = 1;
   out.recognition.parts = 1;
   out.recognition.threads = 1;
   out.recognition.lines = {
       {QRect(16, 10, 200, 24), 0, 0, false},
       {QRect(16, 50, 240, 22), 0, 0, false},
       {QRect(16, 90, 120, 22), 0, 0, false},
       {QRect(16, 130, 200, 22), 0, 0, false},
       {QRect(16, 170, 360, 22), 0, 0, false},
   };
   // Word 0: "IW" with per-symbol boxes (low-confidence 'W' over the heart emoji).
   Word iw;
   iw.text = QStringLiteral("IW");
   iw.confidence = 43.f;
   iw.line = 0;
   iw.lineHeight = 24;
   iw.symbols = {{QRect(20, 14, 8, 16), 95.f, 1}, {QRect(40, 12, 22, 20), 25.f, 1}};
   iw.rect = QRect(20, 14, 8, 16).united(QRect(40, 12, 22, 20));
   out.recognition.words = {
       iw,
       makeWord(QStringLiteral("this"), QRect(70, 14, 40, 16), 96.f, 0, 24),
       makeWord(QStringLiteral("https://"), QRect(20, 52, 76, 16), 95.f, 1),
       makeWord(QStringLiteral("put.gd/demo"), QRect(98, 52, 110, 16), 95.f, 1),
       makeWord(QStringLiteral("新浪"), QRect(20, 92, 36, 18), 94.f, 2),
       makeWord(QStringLiteral("网"), QRect(58, 92, 18, 18), 94.f, 2),
       makeWord(QStringLiteral("ops@testcorp.dev"), QRect(20, 132, 180, 16), 97.f, 3),
       makeWord(syntheticToken, QRect(20, 172, 340, 16), 97.f, 4),
   };
   // Reread group 1 (faint, deduplicates overlapping word, keeps new faint token).
   if (in.options->candidates) {
    BackendRereadGroup faint;
    faint.deduplicateOverlaps = true;
    faint.lines = {{QRect(16, 210, 300, 20), 0, 0, false}};
    faint.words = {
        makeWord(QStringLiteral("ops@testcorp.dev"), QRect(20, 132, 180, 16), 90.f, 0),
        makeWord(QStringLiteral("faint@testcorp.io"), QRect(20, 212, 180, 16), 80.f, 0),
    };
    out.rereads.append(std::move(faint));
   }
   return out;
  };

  JobOptions opts;
  opts.directories.clear(); // proves Tesseract is never invoked
  opts.words = true;
  opts.candidates = true;
  opts.colour = canvas.colourView();
  opts.emojiTemplates = &templates;

  const JobResult job = recognizeImage(canvas.greyView(), opts, &backend);
  QVERIFY(backend.warmStarted);
  QVERIFY(backend.recognized);
  QVERIFY2(job.error.isEmpty(), qPrintable(job.error));
  QCOMPARE(job.engineVersion, QStringLiteral("fake-paddle 1.0"));
  QCOMPARE(job.text,
           QString::fromUtf8("I \u2764\ufe0f this\nhttps://put.gd/demo\n新浪网\nops@testcorp.dev\n") + syntheticToken);

  const putgd::TextResult textResult = toTextResult(job, opts);
  QCOMPARE(textResult.engineVersion, QStringLiteral("fake-paddle 1.0"));
  QCOMPARE(textResult.text, job.text);
  // Copied words must exclude the faint reread word.
  for (const auto& w : textResult.words) {
   QVERIFY(w.text != QLatin1String("faint@testcorp.io"));
  }
  // Candidates must include the non-overlapping faint reread word exactly once,
  // and must NOT duplicate the overlapping "ops@testcorp.dev" from the faint pass.
  int emailCount = 0;
  int faintCount = 0;
  QList<putgd::editor::RecognizedWord> layerWords;
  QList<putgd::editor::RecognizedWord> redactCandidates;
  for (const auto& w : textResult.words) {
   layerWords.append({w.text, w.rect, w.confidence, 0, w.second});
  }
  for (const auto& w : textResult.candidates) {
   if (w.text == QLatin1String("ops@testcorp.dev")) ++emailCount;
   if (w.text == QLatin1String("faint@testcorp.io")) ++faintCount;
   redactCandidates.append({w.text, w.rect, w.confidence, 0, w.second});
  }
  QCOMPARE(emailCount, 1);
  QCOMPARE(faintCount, 1);

  // TextLayer consumes the engine-agnostic result identically (and assigns line indices).
  QList<putgd::editor::RecognizedCode> codes;
  putgd::editor::TextLayer::exclude(layerWords, codes, {QRect(20, 52, 200, 16)});
  QList<putgd::editor::RecognizedCode> emptyCodes;
  putgd::editor::TextLayer::exclude(redactCandidates, emptyCodes, {});
  putgd::editor::TextLayer layer;
  layer.set(1, layerWords, codes);
  layer.selectAll();
  QVERIFY(!layer.selectedText().contains(QLatin1String("put.gd/demo")));
  QVERIFY(layer.selectedText().contains(QLatin1String("ops@testcorp.dev")));

  // QuickRedact matches both email and key from the fake backend's candidates.
  const auto matches = putgd::editor::quickRedact::find(redactCandidates, {QStringLiteral("email"), QStringLiteral("key")});
  bool foundEmail = false, foundFaintEmail = false, foundKey = false;
  QStringList debugSummary;
  for (const auto& m : matches) {
   QStringList matchedTexts;
   for (const int idx : m.words) matchedTexts.append(redactCandidates[idx].text);
   debugSummary.append(m.category + QStringLiteral(":") + matchedTexts.join(QLatin1Char(',')));
   if (m.category == QLatin1String("email") && matchedTexts.contains(QLatin1String("ops@testcorp.dev"))) foundEmail = true;
   if (m.category == QLatin1String("email") && matchedTexts.contains(QLatin1String("faint@testcorp.io"))) foundFaintEmail = true;
   if (m.category == QLatin1String("key") && matchedTexts.contains(syntheticToken)) foundKey = true;
  }
  QVERIFY2(foundEmail, qPrintable(debugSummary.join(QStringLiteral(" | "))));
  QVERIFY2(foundFaintEmail, qPrintable(debugSummary.join(QStringLiteral(" | "))));
  QVERIFY2(foundKey, qPrintable(debugSummary.join(QStringLiteral(" | "))));
 }

 void fakeBackendErrorPropagates() {
  Canvas canvas(120, 40, Rgb{255, 255, 255});
  FakeBackend backend;
  backend.fn = [](const BackendInput&) {
   BackendOutput out;
   out.error = QStringLiteral("engine_unavailable");
   return out;
  };
  JobOptions opts;
  const JobResult job = recognizeImage(canvas.greyView(), opts, &backend);
  QCOMPARE(job.error, QStringLiteral("engine_unavailable"));

  // Non-ASCII backend version metadata is omitted instead of breaking wire decoding.
  JobResult badVersion;
  badVersion.text = QStringLiteral("ok");
  badVersion.engineVersion = QString::fromUtf8("PaddleOCR 1.0 \xce\xb2");
  const putgd::TextResult sanitized = toTextResult(badVersion, opts);
  QCOMPARE(sanitized.text, QStringLiteral("ok"));
  QVERIFY(sanitized.engineVersion.isEmpty());
 }

 void ortLoaderVersionedCandidateDiscovery() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const auto touch = [&](const QString& rel) {
   const QString full = dir.filePath(rel);
   QDir().mkpath(QFileInfo(full).path());
   QFile f(full);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("stub");
  };
  touch(QStringLiteral("sys/libonnxruntime.so.1.19"));
  touch(QStringLiteral("sys/libonnxruntime.so.1.21"));
  touch(QStringLiteral("sys/libonnxruntime.so.1.23"));
  touch(QStringLiteral("sys/libonnxruntime.so.1.21.0"));
  touch(QStringLiteral("sys/libonnxruntime.so.1.abc"));
  touch(QStringLiteral("sys/libother.so.1.25"));

  const QStringList versioned = OrtRuntime::versionedCandidatesIn(dir.filePath(QStringLiteral("sys")), 21);
  QCOMPARE(versioned, (QStringList{dir.filePath(QStringLiteral("sys/libonnxruntime.so.1.23")),
                                   dir.filePath(QStringLiteral("sys/libonnxruntime.so.1.21"))}));

  // Prefix candidates precede system libonnxruntime.so.1 (including Debian/Ubuntu
  // multiarch lib/x86_64-linux-gnu/putgd), and symlinks escaping the prefix are refused.
  touch(QStringLiteral("outside/libonnxruntime.so.1"));
  touch(QStringLiteral("prefix/lib/x86_64-linux-gnu/putgd/libonnxruntime.so.1"));
  touch(QStringLiteral("prefix/lib/putgd/libonnxruntime.so.1"));
  QDir().mkpath(dir.filePath(QStringLiteral("prefix/lib")));
  QVERIFY(QFile::link(dir.filePath(QStringLiteral("outside/libonnxruntime.so.1")),
                      dir.filePath(QStringLiteral("prefix/lib/libonnxruntime.so.1"))));
  const QStringList defaults = OrtRuntime::defaultCandidates(dir.filePath(QStringLiteral("prefix")));
  QVERIFY(defaults.size() >= 3);
  QVERIFY(defaults.indexOf(dir.filePath(QStringLiteral("prefix/lib/x86_64-linux-gnu/putgd/libonnxruntime.so.1"))) >= 0);
  QVERIFY(defaults.indexOf(dir.filePath(QStringLiteral("prefix/lib/putgd/libonnxruntime.so.1"))) >= 0);
  QVERIFY(defaults.indexOf(dir.filePath(QStringLiteral("prefix/lib/x86_64-linux-gnu/putgd/libonnxruntime.so.1"))) <
          defaults.indexOf(QStringLiteral("libonnxruntime.so.1")));
  QVERIFY(defaults.indexOf(dir.filePath(QStringLiteral("prefix/lib/putgd/libonnxruntime.so.1"))) <
          defaults.indexOf(QStringLiteral("libonnxruntime.so.1")));
  QVERIFY(!defaults.contains(dir.filePath(QStringLiteral("prefix/lib/libonnxruntime.so.1"))));
 }

 void ortLoaderMissingGracefulAndLiveProbeWhenPresent() {
  const OrtRuntime missing = OrtRuntime::load({QStringLiteral("/nonexistent/putgd/libonnxruntime.so.1")});
  QVERIFY(!missing.available());
  QCOMPARE(missing.api(), nullptr);
  QVERIFY(!missing.error().isEmpty());

  const OrtRuntime& live = OrtRuntime::shared();
  if (live.available()) {
   QVERIFY(live.api() != nullptr);
   QVERIFY(!live.version().isEmpty());
   QVERIFY(!live.libraryPath().isEmpty());
   OrtEnv* env = nullptr;
   OrtStatus* status = live.api()->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "putgd-test", &env);
   QVERIFY2(status == nullptr, status ? live.api()->GetErrorMessage(status) : "");
   QVERIFY(env != nullptr);
   live.api()->ReleaseEnv(env);
  }
 }
};

QTEST_APPLESS_MAIN(OcrSeam)
#include "test_ocr_seam.moc"
