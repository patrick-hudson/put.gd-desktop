#pragma once
#include <cstddef>
#include <cstdint>

// Single source of truth for the pinned PP-OCRv5 Mobile English model pack
// (#2364). Header-only with zero QtNetwork/OpenSSL/ORT dependencies so both
// putgd_core (downloader/status) and putgd-ocr (confined inference) enforce the
// exact same filenames, byte sizes and SHA-256 digests.
namespace putgd::paddleManifest {

struct Entry {
 const char* fileName;
 const char* url;
 int64_t bytes;
 const char* sha256;
};

inline constexpr char packId[] = "ppocrv5-mobile-en";
inline constexpr char packName[] = "PP-OCRv5 Mobile English";
inline constexpr char packLicense[] = "Apache-2.0";
inline constexpr char ownerSentinel[] = ".putgd-pack-owner";

inline constexpr Entry entries[] = {
 {
  "det.onnx",
  "https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_det_onnx/resolve/e6f4fa85f00e168c862bc462aebca69eef9b3d3d/inference.onnx",
  4826518,
  "a431985659dc921974177a95adcfbb90fd9e51989a5e04d70d0b75f597b6e61d",
 },
 {
  "rec.onnx",
  "https://huggingface.co/PaddlePaddle/en_PP-OCRv5_mobile_rec_onnx/resolve/3fafbc3b5dcf93dd72add9f48368be8a3a2cd33b/inference.onnx",
  7848423,
  "b5f833dfc5d0eb71da397b4efa06ebeee9b431b690a47d6af40d77d8eabc557f",
 },
 {
  "ppocrv5_en_dict.txt",
  "https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/5cf92330404ea5860077b488557bdce2268e980e/ppocr/utils/dict/ppocrv5_en_dict.txt",
  1416,
  "e025a66d31f327ba0c232e03f407ae8d105e1e709e7ccb3f408aa778c24e70d6",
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
