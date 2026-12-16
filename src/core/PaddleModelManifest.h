#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Single source of truth for the pinned PP-OCRv6 Tiny model pack (#2364).
// Header-only with zero QtNetwork/OpenSSL/ORT dependencies so putgd_core
// (downloader/status/protocol) and putgd-ocr (confined inference) enforce the
// exact same filenames, byte sizes, SHA-256 digests and language coverage.
namespace putgd::paddleManifest {

struct Entry {
 const char* fileName;
 const char* url;
 int64_t bytes;
 const char* sha256;
};

inline constexpr char packId[] = "ppocrv6-tiny";
inline constexpr char packName[] = "PP-OCRv6 Tiny";
inline constexpr char packLicense[] = "Apache-2.0";
inline constexpr char dictFileName[] = "ppocrv6_rec.yml";
inline constexpr char ownerSentinel[] = ".putgd-pack-owner";

// Previous put.gd-managed pack IDs and pack-exclusive filenames so upgrades
// and deletion from earlier installs never trip unexpected-file safety refusals.
inline constexpr const char* retiredPackIds[] = {
 "ppocrv5-mobile-en",
};
inline constexpr std::size_t retiredPackIdCount = sizeof(retiredPackIds) / sizeof(retiredPackIds[0]);

inline constexpr const char* retiredFileNames[] = {
 "ppocrv5_en_dict.txt",
};
inline constexpr std::size_t retiredFileNameCount = sizeof(retiredFileNames) / sizeof(retiredFileNames[0]);

// Tesseract-style language codes genuinely covered by PP-OCRv6 Tiny's 6,904-char
// dictionary (English, Simplified Chinese, and Latin-script languages whose
// alphabets are present in ASCII + Latin-1 + Latin Extended-A). Scripts absent
// or incomplete in the dictionary (Cyrillic, Arabic, Hebrew, Greek prose,
// Korean, Japanese kana, Indic/SE Asian, Traditional Chinese, Romanian comma-
// below, Azerbaijani, Uzbek U+02BB/U+02BC & Cyrillic, Vietnamese) are
// intentionally excluded.
inline constexpr const char* supportedLanguages[] = {
 "afr", "cat", "ces", "chi_sim", "cym", "dan", "deu", "eng", "est",
 "eus", "fin", "fra", "gle", "glg", "hrv", "hun", "ind", "isl", "ita",
 "lav", "lit", "mlt", "msa", "nld", "nor", "pol", "por", "slk", "slv",
 "spa", "sqi", "swa", "swe", "tur",
};
inline constexpr std::size_t supportedLanguageCount = sizeof(supportedLanguages) / sizeof(supportedLanguages[0]);

inline bool supportsLanguage(const char* id) {
 if (!id || !*id) return false;
 for (std::size_t i = 0; i < supportedLanguageCount; ++i) {
  if (std::strcmp(supportedLanguages[i], id) == 0) return true;
 }
 return false;
}

inline constexpr Entry entries[] = {
 {
  "det.onnx",
  "https://huggingface.co/PaddlePaddle/PP-OCRv6_tiny_det_onnx/resolve/2ba1506c0380b8f0b03dd142459aac66d4421f6c/inference.onnx",
  1780590,
  "193bab7a04fca699a6c82e6abb5b81bdb28177f0abd4062552b04908dafb19f8",
 },
 {
  "rec.onnx",
  "https://huggingface.co/PaddlePaddle/PP-OCRv6_tiny_rec_onnx/resolve/2612ab37152ae0a677521bae4e1e3d4fb4cf7c30/inference.onnx",
  4462639,
  "9ef676d6ed3c88256a2d92c640c44f25b0c40947e111b14b8be8f594091563e6",
 },
 {
  "ppocrv6_rec.yml",
  "https://huggingface.co/PaddlePaddle/PP-OCRv6_tiny_rec_onnx/resolve/2612ab37152ae0a677521bae4e1e3d4fb4cf7c30/inference.yml",
  55571,
  "66170210bad538e83fff3c4a3867e547d6bf20b50d64b20347c4b913f3034ea1",
 },
 {
  "LICENSE",
  "https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/5cf92330404ea5860077b488557bdce2268e980e/LICENSE",
  11376,
  "3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e",
 },
};

inline constexpr std::size_t entryCount = sizeof(entries) / sizeof(entries[0]);

} // namespace putgd::paddleManifest
