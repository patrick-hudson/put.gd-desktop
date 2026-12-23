#pragma once
#include "RecognitionBackend.h"
#include <QByteArray>
#include <QList>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <thread>

// Pure-C++ PP-OCRv6 Tiny inference backend via CPU-only ONNX Runtime C API
// (dlopen through OrtRuntime; zero OpenCV, zero DT_NEEDED on libonnxruntime).
// Implements the validated Turbo configuration (#2364):
//  - Post-confinement preWarm() overlaps ORT dlopen + det init with pixel transfer
//  - Background rec session preload during det execution, with det destroyed before rec
//  - SHARED_SESSION multi-worker rec (1 shared OrtSession, intra_op=1,
//    DisableMemPattern, use_env_allocators=0, up to 6 physical cores in reading order)
//    for compact pure-CNN recognizers (<= 5 MiB), with 1xN fallback for larger models
//  - DBNet detection at the picture's own size, in overlapping tiles + pure-C++ CCL
//    with clamped perimeter min(exposedEdges, 2*(bw+bh)) + unclip
//  - H=48 aspect-preserving resize + ultra-wide chunking + vectorized CTC decode
//  - Mandatory CTC timestep-to-x sub-line Word & Symbol box slicing + gap splitting.
namespace putgd::ocr {

struct PinnedModelFile {
 QString fileName;
 qint64 bytes = 0;
 QString sha256; // lowercase 64-hex SHA-256
};

// No filesystem capability is granted for the helper's compiled-in pack.
inline constexpr int bundledModelFd = -2;

struct PaddleOptions {
 QString modelDir;
 // Optional pre-validated open directory descriptor (from openSafeModelDirectory,
 // non-owning). When >= 0, PaddleEngine reads model files strictly via openat()
 // on this descriptor without re-resolving modelDir by pathname.
 int modelDirFd = -1;
 // Optional explicit ORT library probe candidates (empty => OrtRuntime::shared()).
 QStringList ortCandidates;

 // When true (always enabled by production putgd-ocr), bypasses filename
 // discovery and enforces exact manifest filenames, byte sizes and SHA-256
 // digests on the exact bytes handed to inference (Sol S1).
 bool requirePinnedManifest = false;
 PinnedModelFile expectedDet;
 PinnedModelFile expectedRec;
 PinnedModelFile expectedDict;
 PinnedModelFile expectedLicense;

 // DBNet detection parameters (locked from Stage 0).
 float detThreshold = 0.3f;
 float detBoxThreshold = 0.5f;
 float detUnclipRatio = 1.5f;
 int detMinBoxSize = 3;
 // How far each box is widened on both sides before it is read, in box heights.
 float detWiden = 2.0f;
 int detMaxBoxes = 4096;

 // The largest side, in picture pixels, detection reads in one piece; a larger
 // picture is read in overlapping tiles. Never scale a large picture down to
 // fit instead: small text disappears and Quick redact leaves it readable (#2851).
 // The tile's size bounds detection's memory.
 int tileMaxSide = 960;
 int tileOverlap = 128;
 // From this many pixels on, a picture is found and read one row of tiles at a time, so that a result cut at the time
 // budget has text at all (#3116). A 4K screen is below it: finding its lines first takes little of the time, and less memory.
 qint64 byRowsPixels = 10000000;

 // SVTR recognition parameters (locked from Stage 0).
 int recHeight = 48;
 int recMinWidth = 32;
 int recMaxWidth = 2048;
 // Minimum mean CTC confidence [0, 1] to keep a recognized word in copied text
 // (all recognized words remain in unfiltered candidates for Quick redact).
 float recMinConfidence = 0.15f;

 // Maximum worker/intra-op threads (0 => physical CPU cores within affinity, capped at 6).
 int intraOpThreads = 0;
 // Maximum recognizer model byte size eligible for SHARED_SESSION multi-worker
 // execution (1 shared OrtSession with intra_op=1 across N worker threads).
 // Compact pure-CNN models like PP-OCRv6_tiny_rec (4.46 MB) scale ~6x without
 // thrashing L3; larger SVTR models fall back to 1xN intra-op parallelism.
 // Set to 0 to force 1xN sequential crop execution.
 qint64 sharedRecMaxModelBytes = 5ll * 1024 * 1024;
 // Preload recSession on a background thread during det execution when the
 // recognizer fits within sharedRecMaxModelBytes.
 bool preloadRec = true;

 // Fail-closed file size caps against corrupt/malicious inputs.
 qint64 maxModelBytes = 64ll * 1024 * 1024;
 qint64 maxDictBytes = 2ll * 1024 * 1024;

 // Optional test-only hooks for deterministic deadline/fault-injection testing.
 // Always nullptr in production.
 struct TestHooks {
  std::function<void(const std::atomic<bool>* cancel)> onWarmBeforeDetSession;
  std::function<void()> onWarmDone;
  std::function<void(bool asyncTimerActive, bool cancelAlreadySet)> onRecJoinWatchdogArmed;
  std::function<void(const std::atomic<bool>* cancel)> onRecPreloadBeforeSession;
  std::function<void(const std::atomic<bool>* timedOut)> onBeforeDetRun;
  std::function<void(bool terminatedOk)> onDetRunTerminated;
  std::function<void(bool runSucceeded)> onDetRunResult;
  bool failRunOptionsCreate = false;
 };
 const TestHooks* testHooks = nullptr;
};

struct PaddleModelFiles {
 QString detPath;
 QString recPath;
 QString dictPath;
 bool detIsOrt = false;
 bool recIsOrt = false;
};

struct PaddleTile {
 QRect rect; // source image coordinates
 // True when the corresponding tile border is an internal split boundary
 // (not the outer edge of the full image).
 bool internalLeft = false;
 bool internalRight = false;
 bool internalTop = false;
 bool internalBottom = false;
};

enum PaddleInternalEdge : uint8_t {
 PaddleEdgeNone = 0,
 PaddleEdgeLeft = 1 << 0,
 PaddleEdgeRight = 1 << 1,
 PaddleEdgeTop = 1 << 2,
 PaddleEdgeBottom = 1 << 3,
};

struct PaddleBox {
 QRect rect; // source image coordinates
 float score = 0.0f;
 bool touchesInternalEdge = false;
 uint8_t internalEdges = PaddleEdgeNone;
};

struct PaddleCtcToken {
 QString text;
 float confidence = 0.0f; // [0, 1]
 int startStep = 0;       // inclusive timestep index
 int endStep = 0;         // exclusive timestep index
 bool nearlyZero = false; // an "O" the model found hardly likelier than a "0"
};

// Positioned CTC token in source-crop pixel coordinates [x0, x1] (for chunk merging & slicing).
struct PaddleSpanToken {
 QString text;
 float confidence = 0.0f; // [0, 1]
 double x0 = 0.0;         // crop-local pixels [0, cropWidth]
 double x1 = 0.0;
 double stepWidth = 1.0;  // crop-local pixels per CTC timestep
 bool nearlyZero = false; // as in PaddleCtcToken
};

namespace paddle {

// Validate and discover det (.ort/.onnx), rec (.ort/.onnx), and dictionary
// (ppocrv6_rec.yml / inference.yml / ppocrv5_en_dict.txt / dict.txt) inside
// modelDir. Rejects symlinks, non-regular files, empty files, and oversized files.
bool discoverModels(const QString& modelDir,
                    PaddleModelFiles& out,
                    QString& error,
                    qint64 maxModelBytes = 64ll * 1024 * 1024,
                    qint64 maxDictBytes = 2ll * 1024 * 1024);

// Parse a UTF-8 plain-text character dictionary (index 0 = CTC blank; lines become 1..N).
QStringList parseDictionary(const QByteArray& bytes);

// Parse PostProcess.character_dict from a PaddleOCR inference.yml file
// (index 0 = CTC blank; YAML sequence entries become 1..N).
QStringList parseDictionaryYaml(const QByteArray& bytes);

// Load and parse a dictionary file (.yml/.yaml or plain text) with O_NOFOLLOW + regular-file + size checks.
bool loadDictionary(const QString& dictPath,
                    QStringList& vocab,
                    QString& error,
                    qint64 maxBytes = 2ll * 1024 * 1024);

// A tile's DBNet input size: its own size, rounded to multiples of 32.
QSize dbNetInputSize(int width, int height);

// Plan detection tiles: one for a picture within tileMaxSide, else uniform
// overlapping tiles.
QList<PaddleTile> planTiles(int width, int height, const PaddleOptions& options);

// Pure-C++ DBNet probability map post-processing:
// binarization (> detThreshold), 4-connected CCL with perimeter
// min(exposedEdges, 2*(bw+bh)), DBNet unclip expansion, box-score & size
// filtering, bounded top-score retention (setting *truncated when capped),
// and mapping into tile.rect source coordinates.
QList<PaddleBox> extractDbNetBoxes(const float* probMap,
                                   int mapWidth,
                                   int mapHeight,
                                   const PaddleTile& tile,
                                   const PaddleOptions& options,
                                   bool* truncated = nullptr,
                                   int maxBoxesOverride = 0);

// Cross-tile deduplication and internal-edge clipped-box suppression.
QList<PaddleBox> deduplicateTileBoxes(QList<PaddleBox> boxes);

// Strict-weak-ordering reading-order sort (visual rows top-to-bottom, boxes
// left-to-right within each row). Returns how many boxes come before the first row
// that reaches down to ABOVE.
int sortReadingOrder(QList<PaddleBox>& boxes, int above = std::numeric_limits<int>::max());

// Join the pieces of a line that detection broke at a space, in boxes that
// sortReadingOrder() put in order. Read alone, a short piece has nothing beside it
// that shows how tall its letters are, and "Row" comes out as "RoW" (#3122). Only
// pieces of one height that are no more than a space apart: columns and buttons are not.
void joinLinePieces(QList<PaddleBox>& boxes);

// Widen boxes sideways by share of their height, since detection can stop short of a
// line's first or last characters (the dashes of a PEM header, #2851). A side with
// another box on the same row ends halfway to it, so no text is read twice.
void widenBoxes(QList<PaddleBox>& boxes, int imageWidth, double share);

// CTC greedy decoder over [timesteps, numClasses] probabilities or raw logits.
// Handles blank collapse, repeated-token merging, automatic space class mapping
// when numClasses == vocab.size() + 1, UTF-8 tokens, and out-of-range guards.
QList<PaddleCtcToken> decodeCtcGreedy(const float* output,
                                      int timesteps,
                                      int numClasses,
                                      const QStringList& vocab);

// Convert CTC timestep tokens to crop-local pixel span tokens.
QList<PaddleSpanToken> tokensToCropSpans(const QList<PaddleCtcToken>& tokens,
                                         int timesteps,
                                         int recInputWidth,
                                         int recContentWidth,
                                         int cropWidth,
                                         double cropOffsetX = 0.0);

// Slice crop-local span tokens into tight source-pixel Words and Symbols,
// splitting on whitespace tokens and wide inter-word visual gaps.
QList<Word> sliceSpanWords(const QList<PaddleSpanToken>& spans,
                           const QRect& cropRect,
                           const QSize& imageSize,
                           int lineIndex,
                           float minConfidence = 0.0f);

// Convenience wrapper combining tokensToCropSpans + sliceSpanWords for a single crop.
QList<Word> sliceLineWords(const QList<PaddleCtcToken>& tokens,
                           int timesteps,
                           int recInputWidth,
                           int recContentWidth,
                           const QRect& cropRect,
                           const QSize& imageSize,
                           int lineIndex,
                           float minConfidence = 0.0f);

// Detect physical CPU core count within current CPU affinity mask (capped at maxCores).
int physicalCoreCount(int maxCores = 6);

} // namespace paddle

class PaddleEngine final : public RecognitionBackend {
public:
 explicit PaddleEngine(PaddleOptions options);
 ~PaddleEngine() override;

 QString name() const override { return QStringLiteral("paddle"); }
 bool needsProfile() const override { return false; }
 // Start loading ORT + pinned dict + detSession on a background thread.
 // Safe to call immediately after Landlock/seccomp confinement before input
 // pixels arrive; idempotent if called again via warmStart().
 void preWarm();
 void warmStart(const JobOptions& options, std::chrono::steady_clock::time_point startedAt) override;
 BackendOutput recognize(const BackendInput& input) override;

private:
 struct WarmState;
 void joinWarm(bool cancel = false);
 std::unique_ptr<WarmState> prepareWarmState(const std::atomic<bool>* cancel);

 PaddleOptions options_;
 std::unique_ptr<WarmState> warmState_;
 std::thread warmThread_;
 std::atomic<bool> warmCancel_{false};
 bool warmStarted_ = false;
};

} // namespace putgd::ocr
