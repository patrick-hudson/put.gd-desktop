#pragma once
#include "Recognize.h"
#include <atomic>
#include <chrono>
#include <memory>

// Engine-agnostic recognition seam (#2364).
// Any text-recognition backend (Tesseract today, PaddleOCR in PR 2) implements
// RecognitionBackend and returns standard Recognition (Word + Symbol + Line)
// plus optional Quick-redact-only reread words. recognizeImage() owns input
// validation, CPU affinity, ZXing code reading, emoji scanning/placement, URL
// and unspaced-script joining, CopyFilter, copiedText() and toTextResult().
namespace putgd::ocr {

struct BackendInput {
 GreyView image;
 const JobOptions* options = nullptr;
 const QList<Quad>* codes = nullptr;
 const Profile* profile = nullptr;
 std::chrono::steady_clock::time_point startedAt;
 std::shared_ptr<const std::atomic<bool>> emojiScanning;
};

struct BackendRereadGroup {
 QList<Line> lines;
 QList<Word> words;
 // True when a reread word covered >= 50% by any previously accepted word
 // (first pass or earlier reread) should be skipped, matching Tesseract's
 // faint-line pass; false appends every reread word as an independent candidate.
 bool deduplicateOverlaps = false;
};

struct BackendOutput {
 QString error;
 QString failedLanguage;
 QString engineVersion;
 Recognition recognition;
 // Additional words appended after copiedText() for Quick redact candidates
 // only (never copied). Every word appended here has kept=false, reread=true.
 QList<BackendRereadGroup> rereads;
 // Optional backend-specific minimum word confidence [0, 100] for copied text
 // (word.kept). Words below this floor stay in recognition.words so unfiltered
 // Quick redact candidates still see every recognized word.
 float minCopyConfidence = 0.0f;
 bool truncated = false;
 QStringList used;
 QStringList skipped;
 QStringList dataFiles;
 ScriptCheck script;
 qint64 engineStartMs = 0;
 qint64 recognitionMs = 0;
 qint64 scriptMs = 0;
 qint64 osdMs = 0;
};

class RecognitionBackend {
public:
 virtual ~RecognitionBackend() = default;
 virtual QString name() const = 0;
 // Whether recognizeImage() needs to compute the Tesseract layout Profile
 // via measure(image, areas). Backends that do not use Profile return false
 // to avoid scanning every pixel unnecessarily.
 virtual bool needsProfile() const { return true; }
 // Optional early initialization invoked before ZXing code reading and emoji
 // scanning so model/engine startup overlaps with them.
 virtual void warmStart(const JobOptions& options, std::chrono::steady_clock::time_point startedAt) {
  Q_UNUSED(options);
  Q_UNUSED(startedAt);
 }
 virtual BackendOutput recognize(const BackendInput& input) = 0;
};

} // namespace putgd::ocr
