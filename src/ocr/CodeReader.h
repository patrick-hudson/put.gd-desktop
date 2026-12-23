#pragma once
#include "OcrImage.h"
#include <QList>
#include <chrono>

namespace putgd::ocr {
// QR Code, Micro QR Code, Data Matrix and Aztec from the whole grey image, in
// order top to bottom, then left to right, by the centre of their corners.
// Linear barcodes and PDF417 are not read. A code that fails to decode is left
// out. Text content is sanitized; the contract's encoder applies the bounds.
// A large image is searched in tiles; none is begun after END, and CUT is then true.
QList<Code> readCodes(const GreyView& image,std::chrono::steady_clock::time_point end,bool& cut);
}
