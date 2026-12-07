#pragma once
#include "core/Error.h"
#include "core/PaddleModel.h"
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <functional>
#include <memory>

namespace putgd {

struct OcrModelDownloadOptions {
 QString modelDirectory;
 paddleModel::Pack pack = paddleModel::defaultPack();
 int stallTimeoutMs = 60000;
 int totalTimeoutMs = 15 * 60 * 1000;
 // Production CLI mode always keeps this false (HTTPS-only with NoLessSafeRedirectPolicy).
 // Unit/integration tests set true only for loopback 127.0.0.1 mock servers.
 bool allowHttpForTesting = false;
 // Test seams (Sol S2/S4): abort right before publication, simulate
 // unsupported RENAME_EXCHANGE during replacement, or simulate marker write
 // failure after creating `.putgd-pack-owner`.
 bool failPublicationForTesting = false;
 bool failExchangeForTesting = false;
 bool failSentinelWriteForTesting = false;
 std::function<void()> onReaderFenceContendedForTesting;
 std::function<void()> beforeExchangeForTesting;
 int readerFenceTimeoutMs = 15000;
 std::shared_ptr<std::atomic_bool> cancel;
};

// Download, verify SHA-256 + exact byte sizes, and atomically install the
// pinned PP-OCRv5 Mobile English model pack into `options.modelDirectory`.
// Streams progress events to `emitLine` and sets `error` on failure or cancel.
QJsonObject downloadOcrModel(const OcrModelDownloadOptions& options,
                             const std::function<void(const QJsonObject&)>& emitLine,
                             Error& error);

// Hidden CLI mode: `putgd-cli --download-ocr-model [--model-dir <path>]`
bool isOcrModelDownloadMode(int argc, char** argv);
int runOcrModelDownloadMode(int argc, char** argv);

} // namespace putgd
