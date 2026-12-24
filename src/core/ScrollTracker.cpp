// Scrolling capture's matching engine (#1515). See ScrollTracker.h for what it
// does, and for the MIT notice of wayscrollshot and mark-shot, whose band
// matcher (src/stitch/band, crates/shot-stitch) this file ports:
//
//   wayscrollshot, https://github.com/jswysnemc/wayscrollshot
//     commit 703474ad7b94a504306d7a93d21668ee162ebf1c, Copyright (c) 2025
//   mark-shot, https://github.com/jswysnemc/mark-shot
//     commit 4cf891014f584e9199e41a182c13f6f478435115, Copyright (c) 2026 Dhahbi Fadi
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
//
// What was taken, and where it went:
// - profile.rs: brightness per row in column bands from 4% to 96% of the
//   width (Signature, bandOf); here the mean of R+2G+B over every pixel of a
//   band rather than of up to nine sampled columns, and in sixteenths.
// - compare.rs: a row counts only when it is textured (differs from the row
//   above), and an overlap must be long enough (bandScore's evidence rules).
// - adjacent.rs and matching.rs (Candidates::visit): candidates are ordered
//   by their distance from the expected offset, and among the acceptable ones
//   the nearest wins (decide: here only among candidates that are equal, so
//   that lines which differ in a few characters cannot slip by one line).
// - motion.rs: bands that do not move while the rest does do not vote; here
//   per block of the frame (learn, the pinned mask) instead of per band.
// - fixed.rs: what stays at the top and the bottom is kept once; shrinks at
//   once, grows after two observations (pinAfterSteps); here any pinned block.
// - matching.rs find_known, long_image.rs: a frame that does not follow the
//   last one is looked up in the image already built, which grows at both
//   ends (searchStore, Store).
#include "ScrollTracker.h"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>
#include <tuple>
#include <map>
#include <set>
#include <unordered_map>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace putgd::scroll {

const char* toString(TrackStatus s) {
  switch (s) {
    case TrackStatus::Placed: return "placed";
    case TrackStatus::NoMovement: return "no_movement";
    case TrackStatus::Skipped: return "skipped";
    case TrackStatus::CapReached: return "cap_reached";
    case TrackStatus::Invalid: return "invalid";
  }
  return "?";
}

const char* toString(SkipReason r) {
  switch (r) {
    case SkipReason::None: return "none";
    case SkipReason::NoEvidence: return "no_evidence";
    case SkipReason::NoMatch: return "no_match";
    case SkipReason::Ambiguous: return "ambiguous";
    case SkipReason::Contradicted: return "contradicted";
    case SkipReason::HalfDrawn: return "half_drawn";
  }
  return "?";
}

const char* toString(TrackState s) {
  switch (s) {
    case TrackState::Waiting: return "waiting";
    case TrackState::Following: return "following";
    case TrackState::Lost: return "lost";
    case TrackState::Capped: return "capped";
  }
  return "?";
}

// ------------------------------------------------------------------ canvas

uint8_t* MemoryCanvas::rowPtr(long long row, bool create) {
  const long long chunk = row >= 0 ? row / kChunkRows : -((-row + kChunkRows - 1) / kChunkRows);
  if (!cached_ || chunk != cachedChunk_) {
    auto it = chunks_.find(chunk);
    if (it == chunks_.end()) {
      if (!create) return nullptr;
      it = chunks_.emplace(chunk, std::vector<uint8_t>(size_t(kChunkRows) * width_ * 4, 0)).first;
    }
    cached_ = it->second.data();
    cachedChunk_ = chunk;
  }
  return cached_ + size_t(row - chunk * kChunkRows) * width_ * 4;
}

void MemoryCanvas::writeSpan(long long row, int x0, int x1, const uint8_t* bgrx) {
  x0 = std::max(0, x0);
  x1 = std::min(width_, x1);
  if (x1 <= x0) return;
  std::memcpy(rowPtr(row, true) + size_t(x0) * 4, bgrx, size_t(x1 - x0) * 4);
  if (rows_ == 0) {
    top_ = row;
    rows_ = 1;
  } else if (row < top_) {
    rows_ += top_ - row;
    top_ = row;
  } else if (row >= top_ + rows_) {
    rows_ = row + 1 - top_;
  }
}

bool MemoryCanvas::readRow(long long row, uint8_t* bgrx) const {
  if (rows_ == 0 || row < top_ || row >= top_ + rows_) return false;
  const uint8_t* src = const_cast<MemoryCanvas*>(this)->rowPtr(row, false);
  if (src) std::memcpy(bgrx, src, size_t(width_) * 4);
  else std::memset(bgrx, 0, size_t(width_) * 4);
  return true;
}

std::vector<uint8_t> MemoryCanvas::image(long long from, long long to) const {
  std::vector<uint8_t> out;
  if (to <= from) return out;
  out.assign(size_t(to - from) * width_ * 4, 0);
  for (long long r = from; r < to; ++r) readRow(r, &out[size_t(r - from) * width_ * 4]);
  return out;
}

// ------------------------------------------------------------------ signatures

// Per frame: the mean of R+2G+B over each cell (cellPx columns of one row) and
// each voting band, in sixteenths (0..16320), and whether it is textured.
struct ScrollTracker::Signature {
  int h = 0, cells = 0, bands = 0;
  std::vector<uint16_t> cell, cellTex;  // h * cells
  std::vector<uint16_t> band, bandTex;  // h * bands
  std::vector<int> bandLo;              // bands + 1 cell boundaries
  // h * cells: each cell's middle pixel, its colour where its brightness says
  // too little (plain cells; see cellSample). Read while the row is at hand.
  std::vector<uint32_t> sample;
  const uint32_t* sampleRow(int y) const { return &sample[size_t(y) * cells]; }
  const uint16_t* cellRow(int y) const { return &cell[size_t(y) * cells]; }
  const uint16_t* cellTexRow(int y) const { return &cellTex[size_t(y) * cells]; }
  const uint16_t* bandRow(int y) const { return &band[size_t(y) * bands]; }
  const uint16_t* bandTexRow(int y) const { return &bandTex[size_t(y) * bands]; }
  bool sameRow(int y, const Signature& other, int r) const {
    return std::equal(cellRow(y), cellRow(y) + cells, other.cellRow(r)) &&
           std::equal(sampleRow(y), sampleRow(y) + cells, other.sampleRow(r));
  }
};

namespace {

inline unsigned absDiff(unsigned a, unsigned b) { return a > b ? a - b : b - a; }
// Cells with texture a row needs to be taken for a line along the frame's edge (#1796).
constexpr int kEdgeLineCells = 16;

// Rows of a tile: what may disagree as one piece (a sticky header strip that
// moved by its own distance, a box, a side bar) without the page around it
// failing the acceptance.
constexpr int kTileRows = 32;

uint32_t px(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v & 0x00FFFFFFu;
}

// Two pixels are one colour (defined with the static columns' rules below).
bool sameColour(uint32_t a, uint32_t b);
bool nearRgb(uint32_t a, uint32_t b, int lim);

// A cell's colour where its brightness says too little: its middle pixel. A
// plain cell (one that does not differ from the rows above and below it) is
// nearly always one colour across, and where it is not (a border down it) its
// brightness, the mean of all its pixels, is compared as well.
inline uint32_t cellSample(const uint8_t* row, int c, int cellPx, int width) {
  return px(row + size_t(std::min(width - 1, c * cellPx + cellPx / 2)) * 4);
}

// The loops over a row's lanes, eight at a time with SSE2 and one at a time
// without. Lanes are 16 bits; masks are 0 or 1.
#if defined(__SSE2__)
inline __m128i ld(const uint16_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
inline void st(uint16_t* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
inline __m128i absd(__m128i a, __m128i b) { return _mm_or_si128(_mm_subs_epu16(a, b), _mm_subs_epu16(b, a)); }
// 0xFFFF where a <= t
inline __m128i le(__m128i a, __m128i t) { return _mm_cmpeq_epi16(_mm_subs_epu16(a, t), _mm_setzero_si128()); }
inline unsigned hsum(__m128i v) {
  alignas(16) uint16_t x[8];
  _mm_store_si128(reinterpret_cast<__m128i*>(x), v);
  return unsigned(x[0]) + x[1] + x[2] + x[3] + x[4] + x[5] + x[6] + x[7];
}
#endif

// out = 1 where the cell differs from the row above or below by thr or more.
void textureMask(const uint16_t* r, const uint16_t* up, const uint16_t* dn, int n, unsigned thr, uint16_t* out) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(thr - 1)), one = _mm_set1_epi16(1);
  for (; k + 8 <= n; k += 8) {
    const __m128i v = ld(r + k);
    const __m128i flat = _mm_and_si128(le(absd(v, ld(up + k)), t), le(absd(v, ld(dn + k)), t));
    st(out + k, _mm_andnot_si128(flat, one));
  }
#endif
  for (; k < n; ++k) out[k] = uint16_t(absDiff(r[k], up[k]) >= thr || absDiff(r[k], dn[k]) >= thr);
}

// out = 1 where the lane votes: not pinned, and not where it was.
void inclusion(const uint16_t* a, const uint16_t* b, const uint16_t* pin, int n, unsigned tol, uint16_t* out) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(tol)), one = _mm_set1_epi16(1);
  for (; k + 8 <= n; k += 8) {
    const __m128i still = _mm_and_si128(le(absd(ld(a + k), ld(b + k)), t), one);
    st(out + k, _mm_andnot_si128(_mm_or_si128(still, ld(pin + k)), one));
  }
#endif
  for (; k < n; ++k) out[k] = uint16_t(!pin[k] && absDiff(a[k], b[k]) > tol);
}

// accA += agreeing lanes, accI += informative lanes (textured on either side,
// voting on both); returns the agreeing lanes.
unsigned accumulate(const uint16_t* a, const uint16_t* b, const uint16_t* ta, const uint16_t* tb, const uint16_t* ia,
                    const uint16_t* ib, int n, unsigned tol, uint16_t* accA, uint16_t* accI) {
  unsigned total = 0;
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(tol));
  __m128i sum = _mm_setzero_si128();
  for (; k + 8 <= n; k += 8) {
    const __m128i use = _mm_and_si128(_mm_and_si128(_mm_or_si128(ld(ta + k), ld(tb + k)), ld(ia + k)), ld(ib + k));
    const __m128i ok = _mm_and_si128(use, le(absd(ld(a + k), ld(b + k)), t));
    st(accA + k, _mm_add_epi16(ld(accA + k), ok));
    st(accI + k, _mm_add_epi16(ld(accI + k), use));
    sum = _mm_add_epi16(sum, ok);
  }
  total = hsum(sum);
#endif
  for (; k < n; ++k) {
    const unsigned use = unsigned(ta[k] | tb[k]) & ia[k] & ib[k];
    const unsigned ok = use & unsigned(absDiff(a[k], b[k]) <= tol);
    accA[k] = uint16_t(accA[k] + ok);
    accI[k] = uint16_t(accI[k] + use);
    total += ok;
  }
  return total;
}

// Lanes where x is set and y is not.
unsigned countAndNot(const uint16_t* x, const uint16_t* y, int n) {
  unsigned total = 0;
  int k = 0;
#if defined(__SSE2__)
  __m128i sum = _mm_setzero_si128();
  for (; k + 8 <= n; k += 8) sum = _mm_add_epi16(sum, _mm_andnot_si128(ld(y + k), ld(x + k)));
  total = hsum(sum);
#endif
  for (; k < n; ++k) total += unsigned(x[k]) & unsigned(!y[k]);
  return total;
}

// The pinned mask's votes for one row: stay where the textured lane is
// strictly where it was (a pinned part is drawn again the same; a photo's
// smooth cells only look alike) and not where the page moved it; move where
// it is where the page moved it and not where it was. bd: ref's row y + d,
// ad: cur's row y - d (null outside the frame); xd, xa: 1 where those rows
// are under the excluded rectangle, where neither test can tell anything.
void votes(const uint16_t* a, const uint16_t* b, const uint16_t* ta, const uint16_t* tb, const uint16_t* bd,
           const uint16_t* ad, const uint16_t* xd, const uint16_t* xa, int n, unsigned tol, unsigned strict, unsigned page,
           uint16_t* stay, uint16_t* stayFlat, uint16_t* move, uint16_t* astray) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(tol)), ts = _mm_set1_epi16(short(strict)), one = _mm_set1_epi16(1),
                zero = _mm_setzero_si128();
  for (; k + 8 <= n; k += 8) {
    const __m128i va = ld(a + k), vb = ld(b + k);
    const __m128i diff = absd(va, vb);
    const __m128i same = le(diff, t), exact = le(diff, ts);
    const __m128i okD = bd ? _mm_cmpeq_epi16(ld(xd + k), zero) : zero, okA = ad ? _mm_cmpeq_epi16(ld(xa + k), zero) : zero;
    const __m128i here = bd ? _mm_and_si128(okD, le(absd(va, ld(bd + k)), t)) : zero;
    const __m128i there = ad ? _mm_and_si128(okA, le(absd(vb, ld(ad + k)), t)) : zero;
    const __m128i tex = _mm_cmpeq_epi16(_mm_or_si128(ld(ta + k), ld(tb + k)), one);
    // A flat cell votes too, apart, when it is not the page's own background
    // (the flat inside of a cookie banner, a side bar's colour): blank rows
    // of the page that line up by chance must not, and two grey code
    // blocks that do count toward pinning only, not toward this pair.
    const __m128i coloured = _mm_andnot_si128(le(absd(va, _mm_set1_epi16(short(page))), t), _mm_cmpeq_epi16(zero, zero));
    const __m128i away = _mm_and_si128(_mm_andnot_si128(_mm_or_si128(here, there), exact), _mm_or_si128(okD, okA));
    // Stays only where both frames show something: a blank cell beside a
    // line of text over a blank part of the frame before stood nowhere.
    const __m128i both = _mm_cmpeq_epi16(_mm_and_si128(ld(ta + k), ld(tb + k)), one);
    const __m128i s = _mm_and_si128(away, both);
    const __m128i sf = _mm_andnot_si128(tex, _mm_and_si128(away, coloured));
    const __m128i m = _mm_andnot_si128(same, _mm_and_si128(here, _mm_cmpeq_epi16(ld(ta + k), one)));
    // Neither where it was nor where the page moved it, where that can be
    // told: something that changes at its own place.
    const __m128i x = bd ? _mm_and_si128(okD, _mm_andnot_si128(_mm_or_si128(_mm_or_si128(here, there), same), tex)) : zero;
    st(stay + k, _mm_sub_epi16(ld(stay + k), s));
    st(stayFlat + k, _mm_sub_epi16(ld(stayFlat + k), sf));
    st(move + k, _mm_sub_epi16(ld(move + k), m));
    st(astray + k, _mm_sub_epi16(ld(astray + k), x));
  }
#endif
  for (; k < n; ++k) {
    const unsigned diff = absDiff(a[k], b[k]);
    const bool tex = ta[k] | tb[k];
    const bool coloured = absDiff(a[k], page) > tol;
    const bool okD = bd && !xd[k], okA = ad && !xa[k];
    const bool here = okD && absDiff(a[k], bd[k]) <= tol;
    const bool there = okA && absDiff(b[k], ad[k]) <= tol;
    const bool away = diff <= strict && !here && !there && (okD || okA);
    if (away && (ta[k] & tb[k])) ++stay[k];
    else if (away && !tex && coloured) ++stayFlat[k];
    else if (diff > tol && here && ta[k]) ++move[k];
    else if (okD && tex && diff > tol && !here && !there) ++astray[k];
  }
}

// Cells that show something outside what is pinned (open), and those of
// them strictly where they were and showing something there too (a blank
// cell beside a line of text counts as showing something; over a blank part
// of the frame before it, it is not a sign that anything stood still).
void strictStill(const uint16_t* a, const uint16_t* b, const uint16_t* tex, const uint16_t* texB, const uint16_t* pin, int n,
                 unsigned strict, uint16_t* open, uint16_t* still, uint16_t* openSum, uint16_t* stillSum) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(strict)), one = _mm_set1_epi16(1);
  for (; k + 8 <= n; k += 8) {
    const __m128i o = _mm_andnot_si128(ld(pin + k), ld(tex + k));
    const __m128i s = _mm_and_si128(_mm_and_si128(o, ld(texB + k)), _mm_and_si128(le(absd(ld(a + k), ld(b + k)), t), one));
    st(open + k, o);
    st(still + k, s);
    st(openSum + k, _mm_add_epi16(ld(openSum + k), o));
    st(stillSum + k, _mm_add_epi16(ld(stillSum + k), s));
  }
#endif
  for (; k < n; ++k) {
    open[k] = uint16_t(tex[k] & !pin[k]);
    still[k] = uint16_t(open[k] & texB[k] & (absDiff(a[k], b[k]) <= strict));
    openSum[k] = uint16_t(openSum[k] + open[k]);
    stillSum[k] = uint16_t(stillSum[k] + still[k]);
  }
}

// Of the lanes not pinned: differing ones, textured ones, and textured ones
// that are where they were.
void stillCounts(const uint16_t* a, const uint16_t* b, const uint16_t* ta, const uint16_t* tb, const uint16_t* pin,
                 int n, unsigned tol, unsigned& differ, unsigned& inf, unsigned& agree) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(tol)), one = _mm_set1_epi16(1);
  __m128i sd = _mm_setzero_si128(), si = sd, sa = sd;
  for (; k + 8 <= n; k += 8) {
    const __m128i open = _mm_andnot_si128(ld(pin + k), one);
    const __m128i same = _mm_and_si128(le(absd(ld(a + k), ld(b + k)), t), one);
    const __m128i tex = _mm_and_si128(_mm_or_si128(ld(ta + k), ld(tb + k)), open);
    sd = _mm_add_epi16(sd, _mm_andnot_si128(same, open));
    si = _mm_add_epi16(si, tex);
    sa = _mm_add_epi16(sa, _mm_and_si128(tex, same));
  }
  differ += hsum(sd);
  inf += hsum(si);
  agree += hsum(sa);
#endif
  for (; k < n; ++k) {
    if (pin[k]) continue;
    const bool same = absDiff(a[k], b[k]) <= tol;
    differ += !same;
    if (!(ta[k] | tb[k])) continue;
    ++inf;
    agree += same;
  }
}

#if defined(__SSE2__)
// R+2G+B over each 8-pixel cell of a row, times two (sixteenths of the mean).
void cellSums8(const uint8_t* p, int cells, uint16_t* out) {
  const __m128i bgr = _mm_set1_epi32(0x00FFFFFF), green = _mm_set1_epi32(0x0000FF00), zero = _mm_setzero_si128();
  int c = 0;
  for (; c + 2 <= cells; c += 2) {
    const uint8_t* q = p + size_t(c) * 32;
    const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q));
    const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 16));
    const __m128i v2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 32));
    const __m128i v3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 48));
    // Each SAD gives two 64-bit sums; green is added once more.
    const __m128i s0 = _mm_add_epi64(_mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v0, bgr), zero), _mm_sad_epu8(_mm_and_si128(v1, bgr), zero)),
                                     _mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v0, green), zero), _mm_sad_epu8(_mm_and_si128(v1, green), zero)));
    const __m128i s1 = _mm_add_epi64(_mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v2, bgr), zero), _mm_sad_epu8(_mm_and_si128(v3, bgr), zero)),
                                     _mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v2, green), zero), _mm_sad_epu8(_mm_and_si128(v3, green), zero)));
    // [s0.lo + s0.hi, s1.lo + s1.hi] in the two 64-bit lanes.
    const __m128i both = _mm_add_epi64(_mm_unpacklo_epi64(s0, s1), _mm_unpackhi_epi64(s0, s1));
    out[c] = uint16_t(unsigned(_mm_cvtsi128_si32(both)) * 2u);
    out[c + 1] = uint16_t(unsigned(_mm_cvtsi128_si32(_mm_srli_si128(both, 8))) * 2u);
  }
  for (; c < cells; ++c) {
    const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + size_t(c) * 32));
    const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + size_t(c) * 32 + 16));
    __m128i sum = _mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v0, bgr), zero), _mm_sad_epu8(_mm_and_si128(v1, bgr), zero));
    sum = _mm_add_epi64(sum, _mm_add_epi64(_mm_sad_epu8(_mm_and_si128(v0, green), zero),
                                           _mm_sad_epu8(_mm_and_si128(v1, green), zero)));
    const unsigned total = unsigned(_mm_cvtsi128_si32(sum)) + unsigned(_mm_cvtsi128_si32(_mm_srli_si128(sum, 8)));
    out[c] = uint16_t(total * 2u);
  }
}
#endif


void computeSignature(const FrameView& f, int cellPx, const std::vector<int>& bandLo, int cellTexture,
                      int bandTexture, ScrollTracker::Signature& s) {
  const int w = f.width, h = f.height, cells = (w + cellPx - 1) / cellPx, bands = int(bandLo.size()) - 1;
  s.h = h;
  s.cells = cells;
  s.bands = bands;
  s.bandLo = bandLo;
  s.cell.resize(size_t(h) * cells);
  s.cellTex.resize(size_t(h) * cells);
  s.band.resize(size_t(h) * bands);
  s.bandTex.resize(size_t(h) * bands);
  s.sample.resize(size_t(h) * cells);

  const int full = w / cellPx;
  // The mean of a band's cells by a multiplication (2^32 / cells, rounded up).
  std::vector<uint64_t> recip(static_cast<size_t>(bands));
  for (int b = 0; b < bands; ++b) {
    const uint64_t n = uint64_t(bandLo[b + 1] - bandLo[b]);
    recip[size_t(b)] = ((uint64_t(1) << 32) + n - 1) / n;
  }
  for (int y = 0; y < h; ++y) {
    const uint8_t* p = f.row(y);
    uint16_t* out = &s.cell[size_t(y) * cells];
    // R+2G+B over a cell from 32-bit loads: blue and red add up in two
    // 16-bit halves at once, green beside them.
    int c0 = 0;
#if defined(__SSE2__)
    if (cellPx == 8) {
      cellSums8(p, full, out);
      c0 = full;
    }
#endif
    for (int c = c0; c < full; ++c) {
      const uint8_t* q = p + size_t(c) * cellPx * 4;
      uint32_t br = 0, g = 0;
      for (int x = 0; x < cellPx; ++x) {
        uint32_t v;
        std::memcpy(&v, q + 4 * x, 4);
        br += v & 0x00FF00FFu;
        g += (v >> 8) & 0xFFu;
      }
      out[c] = uint16_t(((br & 0xFFFFu) + (br >> 16) + 2u * g) * 16u / unsigned(cellPx));
    }
    if (full < cells) {
      unsigned sum = 0;
      const int n = w - full * cellPx;
      for (int x = full * cellPx; x < w; ++x) sum += unsigned(p[4 * x]) + 2u * p[4 * x + 1] + p[4 * x + 2];
      out[full] = uint16_t(sum * 16u / unsigned(n));
    }
    uint16_t* bo = &s.band[size_t(y) * bands];
    for (int b = 0; b < bands; ++b) {
      unsigned sum = 0;
      for (int c = bandLo[b]; c < bandLo[b + 1]; ++c) sum += out[c];
      bo[b] = uint16_t((uint64_t(sum) * recip[size_t(b)]) >> 32);
    }
    uint32_t* so = &s.sample[size_t(y) * cells];
    for (int c = 0; c < cells; ++c) so[c] = cellSample(p, c, cellPx, w);
  }
  for (int y = 0; y < h; ++y) {
    const uint16_t* r = s.cellRow(y);
    const uint16_t* up = y > 0 ? s.cellRow(y - 1) : r;
    const uint16_t* dn = y + 1 < h ? s.cellRow(y + 1) : r;
    textureMask(r, up, dn, cells, unsigned(cellTexture), &s.cellTex[size_t(y) * cells]);
    const uint16_t* br = s.bandRow(y);
    const uint16_t* bu = y > 0 ? s.bandRow(y - 1) : br;
    const uint16_t* bd = y + 1 < h ? s.bandRow(y + 1) : br;
    textureMask(br, bu, bd, bands, unsigned(bandTexture), &s.bandTex[size_t(y) * bands]);

  }
}

// One pair of rows: agreeing and informative lanes (all lanes 16 bits; the
// texture and inclusion lanes are 0 or 1). Eight lanes at a time with SSE2.
inline void lanes(const uint16_t* a, const uint16_t* b, const uint16_t* ta, const uint16_t* tb,
                  const uint16_t* ia, const uint16_t* ib, int n, unsigned tol, unsigned& agree, unsigned& inf) {
  unsigned A = 0, I = 0;
  int k = 0;
#if defined(__SSE2__)
  {
    const __m128i vtol = _mm_set1_epi16(short(std::min(tol, 0x7FFFu)));
    const __m128i zero = _mm_setzero_si128();
    __m128i accA = zero, accI = zero;
    for (; k + 8 <= n; k += 8) {
      const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + k));
      const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + k));
      const __m128i d = _mm_or_si128(_mm_subs_epu16(va, vb), _mm_subs_epu16(vb, va));
      const __m128i ok = _mm_cmpeq_epi16(_mm_subs_epu16(d, vtol), zero);
      const __m128i tex = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ta + k)),
                                       _mm_loadu_si128(reinterpret_cast<const __m128i*>(tb + k)));
      const __m128i use = _mm_and_si128(_mm_and_si128(tex, _mm_loadu_si128(reinterpret_cast<const __m128i*>(ia + k))),
                                        _mm_loadu_si128(reinterpret_cast<const __m128i*>(ib + k)));
      accI = _mm_add_epi16(accI, use);
      accA = _mm_add_epi16(accA, _mm_and_si128(use, ok));
    }
    alignas(16) uint16_t va[8], vi[8];
    _mm_store_si128(reinterpret_cast<__m128i*>(va), accA);
    _mm_store_si128(reinterpret_cast<__m128i*>(vi), accI);
    for (int j = 0; j < 8; ++j) {
      A += va[j];
      I += vi[j];
    }
  }
#endif
  for (; k < n; ++k) {
    const unsigned d = absDiff(a[k], b[k]);
    const unsigned use = unsigned(ta[k] | tb[k]) & ia[k] & ib[k];
    I += use;
    A += use & unsigned(d <= tol);
  }
  agree += A;
  inf += I;
}

constexpr int kPlainColourTol = 12;
bool plainSameColour(uint32_t a, uint32_t b) {
  if (a == b) return true;
  for (int s = 0; s < 24; s += 8)
    if (std::abs(int((a >> s) & 255u) - int((b >> s) & 255u)) > kPlainColourTol) return false;
  return true;
}

// out = 1 where a cell is the same in both rows: in brightness, and where neither shows
// anything, in colour (see plainSameColour).
void sameLanes(const uint16_t* a, const uint16_t* b, const uint16_t* ta, const uint16_t* tb, const uint32_t* ca,
               const uint32_t* cb, int n, unsigned tol, uint16_t* out) {
  int k = 0;
#if defined(__SSE2__)
  const __m128i t = _mm_set1_epi16(short(tol)), zero = _mm_setzero_si128(), colTol = _mm_set1_epi32(0xFF000000 | kPlainColourTol * 0x010101);
  const auto sameColours = [&](int at) {
    const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ca + at)), y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cb + at));
    return _mm_cmpeq_epi32(_mm_subs_epu8(_mm_or_si128(_mm_subs_epu8(x, y), _mm_subs_epu8(y, x)), colTol), zero);
  };
  for (; k + 8 <= n; k += 8) {
    const __m128i plain = _mm_cmpeq_epi16(_mm_or_si128(ld(ta + k), ld(tb + k)), zero);
    __m128i same = le(absd(ld(a + k), ld(b + k)), t);
    if (_mm_movemask_epi8(plain)) same = _mm_and_si128(same, _mm_or_si128(_mm_packs_epi32(sameColours(k), sameColours(k + 4)), _mm_cmpeq_epi16(plain, zero)));
    st(out + k, _mm_srli_epi16(same, 15));
  }
#endif
  for (; k < n; ++k) out[k] = absDiff(a[k], b[k]) <= tol && ((ta[k] | tb[k]) || plainSameColour(ca[k], cb[k]));
}

}  // namespace

// ------------------------------------------------------------------ the page store

// Per page row: which cells are written (provisional: seen once; verified:
// two frames agreed), and the row's band signature where it is known.
struct ScrollTracker::Store {
  int cells = 0, bands = 0, words = 0;
  long long origin = 0, count = 0;  // rows [origin, origin + count)
  std::vector<uint64_t> prov, ver;  // count * words
  std::vector<uint64_t> once;       // count * words: in seenOnce_, its pixels in the image
  std::vector<uint64_t> again;      // count * words: verified, but a clear look replaces it (doubt())
  // count * cells: plain cells, by vote (see flushPending): the colour most
  // placed frames showed (R+2G+B over 4, in its 256 steps) and its lead
  // (up to 127, and the top bit where it was seen in the page's area).
  std::vector<uint8_t> plainVal, plainVotes;
  // count * cells: the leading colour's middle pixel. Two plain cells are one
  // colour only when that agrees too, not on brightness alone.
  std::vector<uint32_t> plainRgb;
  std::vector<uint64_t> hid;         // count * words: under the excluded rectangle in some placed frame
  std::vector<uint64_t> vis;         // count * words: outside it in some placed frame
  std::vector<uint16_t> band, valid, tex;  // count * bands
  // Page bands observed changing in place while the rest of the frame agreed
  // (#1537: a playing video, an animated banner): dynHits counts changes, dyn
  // marks the band dynamic once it has changed repeatedly (its valid bit is
  // cleared so store comparisons ignore it, while canvas keeps its pixels).
  std::vector<uint8_t> dynHits, dyn;       // count * bands
  std::vector<uint8_t> shown;              // count: a placed frame covered the row

  void init(int c, int b) {
    cells = c;
    bands = b;
    words = (c + 63) / 64;
  }
  bool has(long long r) const { return r >= origin && r < origin + count; }
  void ensure(long long lo, long long hi) {  // rows [lo, hi)
    if (count > 0 && lo >= origin && hi <= origin + count) return;
    long long nlo = count > 0 ? std::min(lo, origin) : lo, nhi = count > 0 ? std::max(hi, origin + count) : hi;
    const long long slack = std::max<long long>(512, (nhi - nlo) / 2);
    if (count > 0 && nlo < origin) nlo -= slack;
    if (count == 0 || nhi > origin + count) nhi += slack;
    const long long n = nhi - nlo;
    std::vector<uint64_t> p(size_t(n) * words, 0), v(size_t(n) * words, 0), h(size_t(n) * words, 0),
        o(size_t(n) * words, 0), on(size_t(n) * words, 0), ag(size_t(n) * words, 0);
    std::vector<uint8_t> pv(size_t(n) * cells, 0), pc(size_t(n) * cells, 0);
    std::vector<uint32_t> pr(size_t(n) * cells, 0);
    std::vector<uint16_t> bd(size_t(n) * bands, 0), vd(size_t(n) * bands, 0), td(size_t(n) * bands, 0);
    std::vector<uint8_t> dh(size_t(n) * bands, 0), dy(size_t(n) * bands, 0);
    std::vector<uint8_t> sh(size_t(n), 0);

    if (count > 0) {
      const size_t at = size_t(origin - nlo);
      std::memcpy(&p[at * words], prov.data(), prov.size() * 8);
      std::memcpy(&v[at * words], ver.data(), ver.size() * 8);
      std::memcpy(&on[at * words], once.data(), once.size() * 8);
      std::memcpy(&ag[at * words], again.data(), again.size() * 8);
      std::memcpy(&pv[at * cells], plainVal.data(), plainVal.size());
      std::memcpy(&pc[at * cells], plainVotes.data(), plainVotes.size());
      std::memcpy(&pr[at * cells], plainRgb.data(), plainRgb.size() * 4);
      std::memcpy(&h[at * words], hid.data(), hid.size() * 8);
      std::memcpy(&o[at * words], vis.data(), vis.size() * 8);
      std::memcpy(&bd[at * bands], band.data(), band.size() * 2);
      std::memcpy(&vd[at * bands], valid.data(), valid.size() * 2);
      std::memcpy(&td[at * bands], tex.data(), tex.size() * 2);
      std::memcpy(&dh[at * bands], dynHits.data(), dynHits.size());
      std::memcpy(&dy[at * bands], dyn.data(), dyn.size());
      std::memcpy(&sh[at], shown.data(), shown.size());
    }
    prov.swap(p);
    ver.swap(v);
    once.swap(on);
    again.swap(ag);
    plainVal.swap(pv);
    plainVotes.swap(pc);
    plainRgb.swap(pr);
    hid.swap(h);
    vis.swap(o);
    band.swap(bd);
    valid.swap(vd);
    tex.swap(td);
    dynHits.swap(dh);
    dyn.swap(dy);
    shown.swap(sh);
    origin = nlo;
    count = n;
  }
  bool seenOnce(long long r, int c) const { return has(r) && ((once[size_t(r - origin) * words + size_t(c >> 6)] >> (c & 63)) & 1); }
  // A plain cell's colour by vote, where no frame wrote more (see flushPending).
  bool plain(long long r, int c) const { return has(r) && plainVotes[size_t(r - origin) * cells + size_t(c)] != 0; }
  // The lead of the colour voted at a plain cell (0 where none).
  int lead(long long r, int c) const { return has(r) ? plainVotes[size_t(r - origin) * cells + size_t(c)] & 0x7F : 0; }
  // Whether that colour was seen where the screen showed the page (its pixels are the frame's own).
  bool leadFromArea(long long r, int c) const { return has(r) && (plainVotes[size_t(r - origin) * cells + size_t(c)] & 0x80) != 0; }
  int level(long long r, int c) const {
    if (!has(r)) return 0;
    const size_t i = size_t(r - origin) * words + size_t(c >> 6);
    const uint64_t bit = 1ull << (c & 63);
    return (ver[i] & bit) ? 2 : (prov[i] & bit) ? 1 : 0;
  }
  void set(long long r, int c, int lvl) {
    const size_t i = size_t(r - origin) * words + size_t(c >> 6);
    const uint64_t bit = 1ull << (c & 63);
    if (lvl >= 1) prov[i] |= bit;
    if (lvl >= 2) ver[i] |= bit;
  }
  // Under the excluded rectangle in a placed frame and never outside it:
  // only the rectangle kept it from being seen.
  bool hidden(long long r, int c) const {
    if (!has(r)) return false;
    const size_t i = size_t(r - origin) * words + size_t(c >> 6);
    return ((hid[i] & ~vis[i]) >> (c & 63)) & 1;
  }
  uint16_t* bandRow(long long r) { return &band[size_t(r - origin) * bands]; }
  uint16_t* validRow(long long r) { return &valid[size_t(r - origin) * bands]; }
  const uint16_t* bandRow(long long r) const { return &band[size_t(r - origin) * bands]; }
  const uint16_t* validRow(long long r) const { return &valid[size_t(r - origin) * bands]; }
  uint16_t* texRow(long long r) { return &tex[size_t(r - origin) * bands]; }
  const uint16_t* texRow(long long r) const { return &tex[size_t(r - origin) * bands]; }
  uint8_t* dynHitsRow(long long r) { return &dynHits[size_t(r - origin) * bands]; }
  const uint8_t* dynRow(long long r) const { return &dyn[size_t(r - origin) * bands]; }
  bool isDyn(long long r, int k) const { return has(r) && dyn[size_t(r - origin) * bands + size_t(k)] != 0; }
  bool markDyn(long long r, int k) {
    if (!has(r)) return false;
    const size_t i = size_t(r - origin) * bands + size_t(k);
    const bool added = dyn[i] == 0;
    dyn[i] = 1;
    valid[i] = 0;
    return added;
  }
};

// ------------------------------------------------------------------ tracker

ScrollTracker::ScrollTracker(TrackerCanvas& canvas, TrackerOptions options)
    : canvas_(canvas), opts_(options), last_(std::make_unique<Signature>()), work_(std::make_unique<Signature>()),
      prev_(std::make_unique<Signature>()), store_(std::make_unique<Store>()), waitingSig_(std::make_unique<Signature>()) {
  opts_.cellPx = std::clamp(opts_.cellPx, 1, 64);
  opts_.blockRows = std::clamp(opts_.blockRows, 1, 64);
  opts_.bands = std::clamp(opts_.bands, 1, 64);
}

const ScrollTracker::Signature* ScrollTracker::prevSig() const {
  if (!prevHasPos_) return nullptr;
  return prevIsLast_ ? last_.get() : prev_.get();
}

ScrollTracker::~ScrollTracker() = default;

std::vector<uint8_t> ScrollTracker::pinnedMask(int& blockCols, int& blockRowsOut) const {
  blockCols = cells_;
  blockRowsOut = blockRowCount_;
  return closed_;
}

// The incoming frame's lanes that do not vote, at band and at cell level:
// pinned blocks, and whatever stood still since the reference frame (a
// pinned part not yet learned, the flat inside of a header lying over text
// the page moved under it, or a coincidence). The same for the reference
// frame's rows, since the mask is in the frame's coordinates. Called only
// for a frame that moved: a frame that did not is all still.
void ScrollTracker::computeExcluded(const Signature& cur, const Signature& ref, long long refPos) {
  const int B = cur.bands, C = cur.cells, H = cur.h;
  for (std::vector<uint8_t>& rows : front_) rows.clear();
  bandIncl_.resize(size_t(H) * B);
  cellIncl_.resize(size_t(H) * C);
  texturedRows_.assign(size_t(H) + 1, 0);
  std::vector<uint16_t> openRow(static_cast<size_t>(C)), stillRow(static_cast<size_t>(C)),
      openSum(static_cast<size_t>(C), 0), stillSum(static_cast<size_t>(C), 0);
  texTile_.assign(size_t((H + kTileRows - 1) / kTileRows) * B, 0);
  stillTile_.assign(texTile_.size(), 0);
  texCellTile_.assign(texTile_.size(), 0);
  for (int y = 0; y < H; ++y) {
    const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
    const uint16_t* tex = cur.bandTexRow(y);
    const uint16_t* pin = &bandPinned16_[size_t(brow) * B];
    const long long pRef = refPos + y;
    const uint8_t* sd = store_->has(pRef) ? store_->dynRow(pRef) : nullptr;
    const unsigned textured = countAndNot(tex, pin, B);
    texturedRows_[size_t(y) + 1] = texturedRows_[size_t(y)] + (textured >= 2);
    uint16_t* tt = &texTile_[size_t(y / kTileRows) * B];
    for (int k = 0; k < B; ++k) tt[k] = uint16_t(tt[k] + (tex[k] & !pin[k] & !(sd && sd[k])));
    // Cells that stood still, strictly (what is pinned is drawn again the
    // same; lines of text that only look alike are not): per tile and band.
    // Per cell over the tile's rows, then per band once a tile row ends.
    strictStill(cur.cellRow(y), ref.cellRow(y), cur.cellTexRow(y), ref.cellTexRow(y), &closed16_[size_t(brow) * C], C,
                unsigned(opts_.cellTolerance) / 8, openRow.data(), stillRow.data(), openSum.data(), stillSum.data());
    if (sd)
      for (int k = 0; k < B; ++k)
        if (sd[k])
          for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
            openSum[size_t(c)] = uint16_t(openSum[size_t(c)] - openRow[size_t(c)]);
            stillSum[size_t(c)] = uint16_t(stillSum[size_t(c)] - stillRow[size_t(c)]);
          }
    if ((y + 1) % kTileRows == 0 || y + 1 == H) {
      uint16_t* ts = &stillTile_[size_t(y / kTileRows) * B];
      uint16_t* tc = &texCellTile_[size_t(y / kTileRows) * B];
      for (int k = 0; k < B; ++k) {
        unsigned n = 0, t = 0;
        for (int c = cur.bandLo[k]; c < cur.bandLo[k + 1]; ++c) {
          t += openSum[size_t(c)];
          n += stillSum[size_t(c)];
        }
        ts[k] = uint16_t(n);
        tc[k] = uint16_t(t);
      }
      std::fill(openSum.begin(), openSum.end(), 0);
      std::fill(stillSum.begin(), stillSum.end(), 0);
    }
    inclusion(cur.cellRow(y), ref.cellRow(y), &closed16_[size_t(brow) * C], C, unsigned(opts_.cellTolerance),
              &cellIncl_[size_t(y) * C]);
    inclusion(cur.bandRow(y), ref.bandRow(y), &bandPinned16_[size_t(brow) * B], B, unsigned(bandTol_),
              &bandIncl_[size_t(y) * B]);
  }
  // The coarse look's rows: rows of this frame that show something, spread
  // over its height (every k-th row would alias with the lines of a text).
  std::vector<int> rich;
  for (int y = 0; y < H; ++y)
    if (texturedRows_[size_t(y) + 1] > texturedRows_[size_t(y)]) rich.push_back(y);
  anchors_.clear();
  rowStepOf_ = nullptr;
  const size_t n = rich.size();
  if (n > 0) {
    const size_t step = std::max<size_t>(1, size_t(double(n) * 0.6180339887));
    size_t at = 0;
    std::vector<uint8_t> used(n, 0);
    for (size_t i = 0; i < n && anchors_.size() < 64; ++i) {
      while (used[at]) at = (at + 1) % n;
      used[at] = 1;
      anchors_.push_back(rich[at]);
      at = (at + step) % n;
    }
  }
  refreshRefIncl(refPos);
}

void ScrollTracker::refreshRefIncl(long long refPos) {
  const int H = height_, B = int(bandLo_.size()) - 1, C = cells_;
  refBandIncl_ = bandIncl_;
  refCellIncl_ = cellIncl_;
  for (int y = 0; y < H; ++y) {
    const long long p = refPos + y;
    if (!store_->has(p)) continue;
    const uint8_t* sd = store_->dynRow(p);
    uint16_t* rb = &refBandIncl_[size_t(y) * B];
    uint16_t* rc = &refCellIncl_[size_t(y) * C];
    for (int k = 0; k < B; ++k) {
      if (!sd[k]) continue;
      rb[k] = 0;
      for (int c = bandLo_[size_t(k)]; c < bandLo_[size_t(k) + 1]; ++c) rc[c] = 0;
    }
  }
}


void ScrollTracker::Tally::clear(int bandCount, int height) {
  bands = bandCount;
  const size_t tiles = size_t((height + kTileRows - 1) / kTileRows) * size_t(bandCount);
  agree.assign(tiles, 0);
  inf.assign(tiles, 0);
  edgeAgree.assign(tiles, 0);
  agreeSum = infSum = 0;
  rows = texturedRows = 0;
}

void ScrollTracker::Tally::total() {
  agreeSum = infSum = 0;
  for (size_t i = 0; i < agree.size(); ++i) {
    agreeSum += agree[i];
    infSum += inf[i];
  }
}

// Bands of cur row y against ref row y + d (cur row y shows what ref row
// y + d showed), over every row of the overlap, per tile.
void ScrollTracker::bandTally(const Signature& cur, const Signature& ref, int d, Tally& t) const {
  const int H = cur.h, B = cur.bands;
  const int y0 = std::max(0, -d), y1 = std::min(H, H - d);
  t.clear(B, H);
  const unsigned tol = unsigned(bandTol_);
  for (int y = y0; y < y1; ++y) {
    const size_t tile = size_t(y / kTileRows) * B;
    const uint16_t* a = cur.bandRow(y);
    const uint16_t* b = ref.bandRow(y + d);
    const uint16_t* ta = cur.bandTexRow(y);
    const uint16_t* tb = ref.bandTexRow(y + d);
    const uint16_t* ia = &bandIncl_[size_t(y) * B];
    const uint16_t* ib = &refBandIncl_[size_t(y + d) * B];
    const unsigned agreeing = accumulate(a, b, ta, tb, ia, ib, B, tol, &t.agree[tile], &t.inf[tile]);
    t.rows += agreeing >= 2;
    if (agreeing == 0) continue;
    const bool hasUp = y > y0;
    const bool hasDn = y + 1 < y1;
    const uint16_t* aUp = hasUp ? cur.bandRow(y - 1) : nullptr;
    const uint16_t* bUp = hasUp ? ref.bandRow(y - 1 + d) : nullptr;
    const uint16_t* iaUp = hasUp ? &bandIncl_[size_t(y - 1) * B] : nullptr;
    const uint16_t* ibUp = hasUp ? &refBandIncl_[size_t(y - 1 + d) * B] : nullptr;
    const uint16_t* aDn = hasDn ? cur.bandRow(y + 1) : nullptr;
    const uint16_t* bDn = hasDn ? ref.bandRow(y + 1 + d) : nullptr;
    const uint16_t* iaDn = hasDn ? &bandIncl_[size_t(y + 1) * B] : nullptr;
    const uint16_t* ibDn = hasDn ? &refBandIncl_[size_t(y + 1 + d) * B] : nullptr;
    uint16_t* tE = &t.edgeAgree[tile];
    for (int k = 0; k < B; ++k) {
      if (!((unsigned(ta[k] | tb[k]) & ia[k] & ib[k]) && absDiff(a[k], b[k]) <= tol)) continue;
      bool edgeOk = (ta[k] & tb[k]) != 0;
      if (!edgeOk) {
        const bool upBad = hasUp && !(iaUp[k] & ibUp[k]) && absDiff(aUp[k], bUp[k]) > tol;
        const bool dnBad = hasDn && !(iaDn[k] & ibDn[k]) && absDiff(aDn[k], bDn[k]) > tol;
        edgeOk = !(upBad || dnBad);
      }
      tE[k] = uint16_t(tE[k] + unsigned(edgeOk));
    }
  }
  if (y0 < y1) t.texturedRows = texturedRows_[size_t(y1)] - texturedRows_[size_t(y0)];
  t.total();
}

// The same for cells, on every second row (or `every`), per tile of bands: the finer
// check that decides between neighbouring offsets and between lines of text
// that differ in a few characters.
void ScrollTracker::cellTally(const Signature& cur, const Signature& ref, int d, Tally& t, int every) const {
  const int H = cur.h, B = cur.bands, C = cur.cells;
  const int y0 = std::max(0, -d), y1 = std::min(H, H - d);
  t.clear(B, H);
  const unsigned tol = unsigned(opts_.cellTolerance);
  std::vector<uint16_t> ca(static_cast<size_t>(C)), ci(static_cast<size_t>(C));
  const auto fold = [&](int tileRow) {
    for (int k = 0; k < B; ++k) {
      unsigned a = 0, i = 0;
      for (int c = cur.bandLo[k]; c < cur.bandLo[k + 1]; ++c) {
        a += ca[size_t(c)];
        i += ci[size_t(c)];
      }
      t.agree[size_t(tileRow) * B + k] = uint16_t(t.agree[size_t(tileRow) * B + k] + a);
      t.inf[size_t(tileRow) * B + k] = uint16_t(t.inf[size_t(tileRow) * B + k] + i);
    }
    std::fill(ca.begin(), ca.end(), 0);
    std::fill(ci.begin(), ci.end(), 0);
  };
  int tileRow = y0 / kTileRows;
  for (int y = y0; y < y1; y += every) {
    if (y / kTileRows != tileRow) {
      fold(tileRow);
      tileRow = y / kTileRows;
    }
    accumulate(cur.cellRow(y), ref.cellRow(y + d), cur.cellTexRow(y), ref.cellTexRow(y + d), &cellIncl_[size_t(y) * C],
               &refCellIncl_[size_t(y + d) * C], C, tol, ca.data(), ci.data());
  }
  if (y0 < y1) fold(tileRow);
  t.total();
}

// Whether the frame shows what ref showed (no movement), by the share of
// textured cells that are where they were, pinned blocks (and dynamic page
// bands, where enough static content remains) left out.
// A browser can draw a page's text anew while it rests: Chrome turns greyscale
// antialiasing into subpixel (LCD) antialiasing some time after scrolling
// stopped, and keeps drawing it so (#1537's A-first row: 16% of the textured
// cells changed in place, every later frame in the new look). Each cell moves
// a little: within twice the cell tolerance nearly all agree where they were,
// where a page moved by even a pixel or a playing video agrees on far fewer.
constexpr unsigned kRedrawTolerance = 2;

bool ScrollTracker::stillFrame(const Signature& cur, const Signature& ref, long long refPos, double* share,
                               bool* redrawn) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  unsigned agree = 0, inf = 0, differ = 0;
  unsigned looseAgree = 0, looseInf = 0, looseDiffer = 0;
  const unsigned looseTol = kRedrawTolerance * unsigned(opts_.cellTolerance);
  if (redrawn) *redrawn = false;
  const int lo = cellLo_, n = cellHi_ - cellLo_;
  std::vector<uint16_t> pinRow;
  bool skippedDyn = false;
  for (int y = 0; y < H; ++y) {
    const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
    const uint16_t* pin = &closed16_[size_t(brow) * C + lo];
    const long long p = refPos + y;
    if (store_->has(p)) {
      const uint8_t* sd = store_->dynRow(p);
      bool rowDyn = false;
      for (int k = 0; k < B; ++k) rowDyn |= sd[k] != 0;
      if (rowDyn) {
        skippedDyn = true;
        pinRow.assign(pin, pin + n);
        for (int k = 0; k < B; ++k)
          if (sd[k])
            for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) pinRow[size_t(c - lo)] = 1;
        pin = pinRow.data();
      }
    }
    stillCounts(cur.cellRow(y) + lo, ref.cellRow(y) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y) + lo, pin, n,
                unsigned(opts_.cellTolerance), differ, inf, agree);
    if (redrawn)
      stillCounts(cur.cellRow(y) + lo, ref.cellRow(y) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y) + lo, pin, n,
                  looseTol, looseDiffer, looseInf, looseAgree);
  }
  if (skippedDyn && inf < 32) {
    agree = inf = differ = 0;
    looseAgree = looseInf = looseDiffer = 0;
    for (int y = 0; y < H; ++y) {
      const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
      stillCounts(cur.cellRow(y) + lo, ref.cellRow(y) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y) + lo,
                  &closed16_[size_t(brow) * C + lo], n, unsigned(opts_.cellTolerance), differ, inf, agree);
      if (redrawn)
        stillCounts(cur.cellRow(y) + lo, ref.cellRow(y) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y) + lo,
                    &closed16_[size_t(brow) * C + lo], n, looseTol, looseDiffer, looseInf, looseAgree);
    }
  }
  const double s = inf > 0 ? double(agree) / inf : (differ == 0 ? 1.0 : 0.0);
  if (share) *share = s;
  if (inf < 32) return differ * 50u < unsigned(H) * unsigned(n) / 20u + 1;  // blank: nothing changed
  if (s >= opts_.stillShare) return true;
  if (redrawn) *redrawn = double(looseAgree) / looseInf >= opts_.stillShare;
  return false;
}

namespace {
// Peaks and fine candidates kept beyond the usual few when they are about as
// good as the best (content that repeats), at most this many, within this
// share of the best.
constexpr size_t kSimilarMax = 16;
constexpr double kSimilarShare = 0.02;
// A frame still to this share of its textured cells is the same picture;
// below it, a movement whose cells agree by kStillMargin more explains it
// better.
constexpr double kStillSure = 0.995;
constexpr double kStillMargin = 0.01;
// A frame that repeats itself within this share of bands of how well the
// pair matches cannot be placed by the pair after skipped frames.
constexpr double kRepeatMargin = 0.05;
// Below a weak pick's own agreement, both on the tiles that moved with it: the
// repeats of a look-alike nearly all lie within 0.14 of it, those of true
// places on real pages 0.35 or more below.
constexpr double kLookAlikeMargin = 0.14;
// A movement whose candidate agrees in kWholeCells of its cells and bands,
// and the whole overlap in kWholeShare, leaving at most half the disagreement
// that standing still leaves, is the page's though it covers too little to be
// accepted (content repeating at the step's distance; a sticky header not
// quite all pinned leaves the whole overlap at 0.95).
constexpr double kWholeCells = 0.99;
constexpr double kWholeShare = 0.90;
// A shorter step that differs from the reference in this share of the rows of
// tiles is a look-alike, not the page with something changing in place. In 36
// captures of a ruler page the wrong ones differed in 96% or more; a real step
// under a caret, a spinner or a 200x40 bar in at most 30%, under a panel of
// 300x160 in 67%. Their cells don't tell them apart: 29 to 87% of them agree at
// the wrong steps, 60 to 91% under the panel (#3071).
constexpr double kLookAlikeRows = 0.80;
// Auto-scroll's wheel step asks for at most this share of the frame
// (SessionOptions::stepFraction).
constexpr double kWheelStepShare = 0.40;
constexpr int kWalk = 32;
// Offsets the quick look by cells looks at more closely, and those it lists
// (searchByCells).
constexpr size_t kCellLooks = 32;
constexpr size_t kCellPeaks = 3;
// A tile counts as explained where at least this many cells were compared.
constexpr unsigned kTileCells = 4;
// A candidate explains a frame better than another one where, of the tiles
// both could explain, it alone explains this many, and this many times those
// the other alone does (betterStep).
constexpr int kBetterTiles = 2;
constexpr int kBetterTimes = 8;
// And this many times where the driver expects the one and not the other.
constexpr int kBetterTimesExpected = 2;
// Offsets closer than this are the same place.
constexpr int kSamePlaceRows = 8;
// Milliseconds between two placed frames compared with the image.
constexpr int kCompareEveryMs = 200;
// Milliseconds a cell looks the same before it counts as at rest: longer than
// a film shows one picture.
constexpr uint32_t kRestMs = 250;
// A step is not doubted (doubtfulStep) that agrees in this share of what was
// compared, nor one of the first placed frames, nor one in which bands and
// rows of tiles that agree throughout hold this share of it. On two recorded
// pages this finds about 4 in 10 wrong joins after a jump past the screen.
// When bands do agree throughout alongside genuine disagreement, also doubt
// the step if the agreeing cells repeat elsewhere at 90% or more across at
// least half of them (a look-alike table copy whose unique column differs).
constexpr double kSureStep = 0.95;
constexpr int kFirstSteps = 3;
constexpr double kAgreesThroughout = 0.45;
constexpr int kMinRepeatShift = 24;
constexpr int kRepeatStoreWindow = 6000;
// orderUnsure: outside the strip the other place may disagree in this share of
// its rows of tiles, and may have this many times fewer agreeing cells.
constexpr double kOneSpot = 0.10;
constexpr double kLessProof = 1.25;
// fitsBetweenRows: the share of cells that lie between two rows, and that at most
// may agree with one of them; how many times the strip's rows are compared at
// least; and how many steps are looked at by cells.
constexpr double kBetweenRows = 0.92;
constexpr double kOnOneRow = 0.80;
constexpr int kWiderTimes = 2;
constexpr size_t kBetweenLooks = 4;
int sliverRows(const TrackerOptions& o, int h) {
  return std::max(o.minOverlapRows, int(std::ceil(o.minOverlapFraction * h)));
}
}  // namespace

// Scores a candidate fully: bands and cells over every row, and whether it
// is acceptable as the page's movement.
// A tile stood still when at least two of its textured cells, and half of
// them, are strictly where they were (what is pinned is drawn again the
// same; photo-like noise only sometimes looks alike).
// Whether what moves with a candidate is a box: in its rows of tiles, at
// least a quarter of the tiles do not move with it (they show something
// else, stood still, or are pinned: an inner scroll area beside text or
// between side bars). A page between a header and a cookie banner that
// nothing has pinned yet moves across the width.
bool ScrollTracker::boxed(const Candidate& c) const {
  const int B = int(bandLo_.size()) - 1, tileBlocks = std::max(1, kTileRows / opts_.blockRows);
  int moving = 0, other = 0;
  for (size_t r = 0; r * size_t(B) < c.moving.size(); ++r) {
    int m = 0, o = 0;
    for (int k = 0; k < B; ++k) {
      const uint8_t v = c.moving[r * size_t(B) + size_t(k)];
      bool pinned = false;
      for (int br = int(r) * tileBlocks; br < std::min(blockRowCount_, (int(r) + 1) * tileBlocks); ++br)
        pinned |= bandPinned16_[size_t(br) * B + size_t(k)] != 0;
      m += v == 1;
      o += v == 2 || (v == 0 && pinned);
    }
    if (m == 0) continue;
    moving += m;
    other += o;
  }
  return 4 * other >= moving + other;
}

// Rows of a frame that show something outside what is pinned or excluded
// (two textured bands or more).
int ScrollTracker::texturedRowCount(const Signature& sig) const {
  const int B = sig.bands;
  int n = 0;
  for (int y = 0; y < sig.h; ++y) {
    const uint16_t* pin = &bandPinned16_[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * B];
    n += countAndNot(sig.bandTexRow(y), pin, B) >= 2;
  }
  return n;
}

bool ScrollTracker::stillTile(size_t i) const { return stillTile_[i] >= 2 && 2 * stillTile_[i] >= texCellTile_[i]; }

void ScrollTracker::judge(Candidate& c, const Tally& bands, const Tally& cells, int y0, int y1,
                          bool allowAllMovingCols, int minOverlapOverride) const {
  const int B = bands.bands;
  const size_t tiles = bands.inf.size();
  unsigned ka = 0, ki = 0, ke = 0, ca = 0, ci = 0;
  for (size_t i = 0; i < tiles; ++i) {
    if (!bands.keptTile(i)) continue;
    ka += bands.agree[i];
    ki += bands.inf[i];
    ke += bands.edgeAgree[i];
    ca += cells.agree[i];
    ci += cells.inf[i];
  }
  // The layer that moved by d, by area: the tiles that move with it, of the
  // tiles of the overlap that show something (that moves, or that stood
  // still). Dense text in a small box must not outweigh a sparser page.
  const int tr0 = y0 / kTileRows, tr1 = (std::max(y0, y1 - 1)) / kTileRows;
  c.moving.assign(tiles, 0);
  int moving = 0, shown = 0, other = 0;
  for (int tr = tr0; tr <= tr1; ++tr)
    for (int k = 0; k < B; ++k) {
      const size_t i = size_t(tr) * B + k;
      const bool m = bands.inf[i] >= 2 && 2 * bands.agree[i] >= bands.inf[i];
      const bool still = stillTile(i);
      c.moving[i] = m ? 1 : (bands.inf[i] >= 2 || still) ? 2 : 0;
      moving += m;
      shown += m || bands.inf[i] >= 2 || still;
      other += !m && !still && bands.inf[i] >= 2;
    }
  // And whether it moved over the frame's height in its columns: per row of
  // tiles in the columns that mostly agree, moving tiles against tiles that
  // stood still. An inner scroll area (a page's own example box under the
  // pointer) moves in a few rows while the text above and below it in the
  // same columns stands still; a page moves everywhere but under a header.
  std::vector<unsigned> colA(size_t(B), 0), colI(size_t(B), 0);
  for (size_t i = 0; i < tiles; ++i) {
    colA[i % size_t(B)] += bands.agree[i];
    colI[i % size_t(B)] += bands.inf[i];
  }
  int movedRows = 0, stillRows = 0;
  auto countCoverage = [&](bool allMovingCols) {
    movedRows = stillRows = 0;
    for (int tr = tr0; tr <= tr1; ++tr) {
      int m = 0, st = 0;
      for (int k = 0; k < B; ++k) {
        if (colI[size_t(k)] == 0) continue;
        if (allMovingCols ? (colA[size_t(k)] == 0) : (2 * colA[size_t(k)] < colI[size_t(k)])) continue;
        const size_t i = size_t(tr) * B + k;
        if (c.moving[i] == 1) ++m;
        else if (stillTile(i)) ++st;
      }
      movedRows += m > st;
      stillRows += st > m;
    }
  };
  countCoverage(false);
  // When dynamic bands exist or during the low-floor dynamic retry, a large
  // full-width playing video (>50% of viewport height) can drop every column
  // below 50% agreement even though the surrounding page moves cleanly and
  // nothing stands still; fall back to columns with agreeing bands (#1537).
  if (movedRows + stillRows == 0 && (hasDyn_ || allowAllMovingCols)) countCoverage(true);
  c.bands = bands.share();
  c.cells = cells.share();
  c.tileAgree = cells.agree;
  c.tileInf = cells.inf;
  c.rowVerdicts = rowVerdicts(cells);
  c.area = shown ? double(moving) / shown : 0.0;
  c.other = shown ? double(other) / shown : 0.0;
  c.movingTiles = moving;
  c.bandsKept = ki ? double(ka) / ki : 0.0;
  c.edgeKept = ka ? double(ke) / ka : 1.0;
  c.cellsKept = ci ? double(ca) / ci : 0.0;
  c.informative = int(bands.infSum);
  c.rows = bands.rows;
  c.coverage = movedRows + stillRows ? double(movedRows) / (movedRows + stillRows) : 0.0;
  const bool agree = (c.bandsKept >= opts_.acceptBands && c.cellsKept >= opts_.acceptCells) ||
                     (c.bandsKept >= opts_.acceptBandsWithCells && c.cellsKept >= opts_.acceptCellsStrong);
  const int minOverlap = minOverlapOverride > 0 ? minOverlapOverride : sliverRows(opts_, height_);
  // During the low-floor dynamic retry (allowAllMovingCols), a playing video
  // occupying up to 90% of the moving column can leave area between 0.08 and
  // minArea while the remaining static captions/edges agree strongly (#2510).
  const double minArea =
      (allowAllMovingCols && c.bandsKept >= 0.90 && c.cellsKept >= 0.85) ? std::min(opts_.minArea, 0.08) : opts_.minArea;
  const bool base = c.area >= minArea && int(ki) >= 4 * opts_.minEvidenceRows && y1 - y0 >= minOverlap;
  c.accepted = base && agree && c.coverage >= opts_.minRowCoverage && c.rows >= opts_.minEvidenceRows;
  // For decide's last lines of a page: at least half the rows of evidence,
  // and either acceptable but for its rows, or agreeing strongly whatever its
  // row coverage. Under a header and a footer the page's last lines fill one
  // row of tiles, while the edges of their text the pinned mask does not
  // quite cover stand still in two (seed 51: 3 px agreeing in every lane,
  // coverage 0.33).
  const bool strong = c.bandsKept >= 0.95 && c.cellsKept >= opts_.acceptCellsStrong;
  c.fewRows = base && !c.accepted && 2 * c.rows >= opts_.minEvidenceRows &&
              ((agree && c.coverage >= opts_.minRowCoverage) || strong);
}

// The coarse look at a candidate: the share of agreeing bands over every
// 16th row of the overlap, the first quarter of them (every 64th) before it
// is given up.
double ScrollTracker::coarseShare(const Signature& cur, const Signature& ref, int d, double abortBelow,
                                  const std::vector<uint16_t>& incl) const {
  const int H = cur.h, B = cur.bands;
  const unsigned tol = unsigned(bandTol_);
  unsigned agree = 0, inf = 0;
  int used = 0;
  for (int y : anchors_) {
    if (y + d < 0 || y + d >= H) continue;
    lanes(cur.bandRow(y), ref.bandRow(y + d), cur.bandTexRow(y), ref.bandTexRow(y + d), &incl[size_t(y) * B],
          &refBandIncl_[size_t(y + d) * B], B, tol, agree, inf);
    ++used;
    if ((used == 8 || used == 24) && inf >= 24 && double(agree) / inf < abortBelow) break;
    if (used == 64) break;
  }
  return inf >= 16 ? double(agree) / inf : 0.0;
}

// Every offset that keeps more than a sliver of overlap, coarse first, then
// the local best of each basin on every row, then cells.
std::vector<ScrollTracker::Candidate> ScrollTracker::searchPair(const Signature& cur, const Signature& ref,
                                                                 int expected, double floorOverride) const {
  std::vector<Candidate> out;
  searchPass(cur, ref, expected, bandIncl_, out, floorOverride);
  // A second layer: when the best candidate leaves much of the frame neither
  // moving with it nor standing still, something else moved too (the page
  // under a dense inner box, or the box over a sparse page). Its tiles are
  // left out of a second coarse look, so the other layer is found, and the
  // decision chooses between them.
  int first = -1;
  for (size_t i = 0; i < out.size(); ++i)
    if (out[i].accepted && (first < 0 || out[i].cells > out[size_t(first)].cells)) first = int(i);
  if (first < 0 || out[size_t(first)].other < opts_.secondLayer) return out;
  const int B = cur.bands, H = cur.h;
  std::vector<uint16_t> masked = bandIncl_;
  const std::vector<uint8_t>& m = out[size_t(first)].moving;
  for (int y = 0; y < H; ++y)
    for (int k = 0; k < B; ++k)
      if (m[size_t(y / kTileRows) * B + k] == 1) masked[size_t(y) * B + k] = 0;
  searchPass(cur, ref, expected, masked, out, floorOverride);
  return out;
}

// Whether an offset explains a tile: nearly every cell compared in it agrees.
bool ScrollTracker::explains(unsigned agree, unsigned inf) const {
  return inf >= kTileCells && agree >= opts_.recoverCells * inf;
}

// Another quick look, by cells and by how many of them agree, where every
// candidate leaves a fifth or more of what the frame shows unexplained. A
// playing video fills whole bands at each offset that keeps it in view: the
// page's own short step agreed in 16% of the bands and was not even listed,
// but in 87% of the cells, where the look-alike taken agreed in 39% (#3152).
// What it finds is listed for decide's comparison only.
void ScrollTracker::searchByCells(const Signature& cur, const Signature& ref, int expected, int uncertainty,
                                  std::vector<Candidate>& out) const {
  int shown = 0, explained = -1;
  for (size_t i = 0; i < texCellTile_.size(); ++i) shown += texCellTile_[i] >= 2;
  for (const Candidate& c : out) {
    if (!c.accepted) continue;
    int n = 0;
    for (size_t i = 0; i < c.moving.size(); ++i) n += texCellTile_[i] >= 2 && (c.moving[i] == 1 || stillTile(i));
    explained = std::max(explained, n);
  }
  if (explained < 0 || explained >= (1.0 - opts_.secondLayer) * shown) return;
  const int H = height_, C = cur.cells, lo = cellLo_, dmax = H - sliverRows(opts_, H);
  if (dmax < 1) return;
  const unsigned tol = unsigned(opts_.cellTolerance);
  std::vector<int> agreeing(size_t(2 * dmax + 1), 0);
  for (int d = -dmax; d <= dmax; ++d) {
    if (d == 0) continue;
    unsigned agree = 0, inf = 0;
    for (int y : anchors_)
      if (y + d >= 0 && y + d < H)
        lanes(cur.cellRow(y) + lo, ref.cellRow(y + d) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y + d) + lo,
              &cellIncl_[size_t(y) * C + lo], &refCellIncl_[size_t(y + d) * C + lo], cellHi_ - lo, tol, agree, inf);
    agreeing[size_t(d + dmax)] = int(agree);
  }
  // The video's cells count here too: its own pattern agrees with itself in
  // half of them at some offset. So the best ones are compared by the tiles
  // they explain.
  std::vector<int> peaks;
  for (int i = 0; i <= 2 * dmax; ++i) {
    const auto from = agreeing.begin() + std::max(0, i - 1), to = agreeing.begin() + std::min(2 * dmax + 1, i + 2);
    if (agreeing[size_t(i)] > 0 && std::max_element(from, to) - agreeing.begin() == i) peaks.push_back(i);
  }
  const auto best = [&](size_t keep) {
    std::sort(peaks.begin(), peaks.end(), [&](int a, int b) {
      return std::make_tuple(-agreeing[size_t(a)], std::abs(a - dmax - expected), a) <
             std::make_tuple(-agreeing[size_t(b)], std::abs(b - dmax - expected), b);
    });
    if (peaks.size() > keep) peaks.resize(keep);
  };
  // A step of most of the frame has few cells to agree in: where the driver
  // expects one, the best there is listed too.
  int there = -1;
  for (int p : peaks)
    if (std::abs(p - dmax - expected) <= uncertainty && (there < 0 || agreeing[size_t(p)] > agreeing[size_t(there)])) there = p;
  best(kCellLooks);
  Tally bands, cells;
  for (int p : peaks) {
    cellTally(cur, ref, p - dmax, cells);
    int& tiles = agreeing[size_t(p)] = 0;
    for (size_t i = 0; i < cells.inf.size(); ++i) tiles += explains(cells.agree[i], cells.inf[i]);
  }
  best(kCellPeaks);
  if (there >= 0 && std::find(peaks.begin(), peaks.end(), there) == peaks.end()) peaks.push_back(there);
  for (int p : peaks) {
    const int d = p - dmax;
    if (std::any_of(out.begin(), out.end(), [&](const Candidate& c) { return c.d == d; })) continue;
    bandTally(cur, ref, d, bands);
    cellTally(cur, ref, d, cells);
    Candidate& c = out.emplace_back();
    c.d = d;
    judge(c, bands, cells, std::max(0, -d), std::min(H, H - d));
  }
}

// One look: every offset that keeps more than a sliver of overlap, coarsely
// (with `incl` for this frame's lanes), then the local best of each basin
// on every row, then cells; the candidates are added to `out`.
void ScrollTracker::searchPass(const Signature& cur, const Signature& ref, int expected,
                               const std::vector<uint16_t>& incl, std::vector<Candidate>& out,
                               double floorOverride) const {
  const int H = cur.h;
  // A limit, not a defect: the pair follows moves up to H less a sliver
  // (minOverlapRows, or minOverlapFraction of H). At the product's smallest
  // region (64 rows) that is 16 rows; a larger move is looked up in the
  // image, which needs the same overlap, so a region that small follows a
  // wheel only when the application animates its notches in small frames.
  const int dmax = H - sliverRows(opts_, H);
  if (dmax < 1) return;
  const int n = 2 * dmax + 1;
  std::vector<float> coarse(size_t(n), 0.f);
  const double floor = floorOverride > 0.0 ? floorOverride : opts_.coarseFloor;
  for (int d = -dmax; d <= dmax; ++d)
    if (d != 0) coarse[size_t(d + dmax)] = float(coarseShare(cur, ref, d, floor, incl));
  std::vector<int> peaks = pickPeaks(coarse, floor, std::clamp(expected, -dmax, dmax) + dmax);
  // Each basin's best on every row; the most promising ones then by cells.
  struct Fine {
    int d = 0;
    Tally bands;
  };
  std::vector<Fine> fine;
  Tally t, tc;
  for (int p : peaks) {
    const int at = p - dmax;
    Fine best;
    double bestShare = -1;
    for (int d = std::max(-dmax, at - 1); d <= std::min(dmax, at + 1); ++d) {
      if (d == 0) continue;
      bandTally(cur, ref, d, t);
      if (t.share() > bestShare) {
        bestShare = t.share();
        best.d = d;
        best.bands = t;
      }
    }
    if (bestShare >= 0) fine.push_back(std::move(best));
  }
  // Best by bands, in steps of 0.01 (a comparison within a tolerance would
  // not be a strict weak ordering); equal ones nearest the expected offset.
  const auto fineKey = [&](const Fine& f) {
    return std::make_tuple(-std::llround(f.bands.share() * 100), std::abs(f.d - expected), f.d);
  };
  std::sort(fine.begin(), fine.end(), [&](const Fine& a, const Fine& b) { return fineKey(a) < fineKey(b); });
  if (!fine.empty()) {
    const double top = fine[0].bands.share();
    std::erase_if(fine, [&](const Fine& f) { return f.bands.share() < top - 0.4; });
  }
  // The five best, and every other one about as good as the best (content
  // that repeats: a far offset that fits as well must be judged, or the one
  // nearest the expected offset wins unopposed; #1515's acceptance lost four
  // rows of a pull request's test table so).
  if (fine.size() > 5) {
    const double top = fine[0].bands.share();
    size_t keep = 5;
    while (keep < fine.size() && keep < kSimilarMax && fine[keep].bands.share() >= top - kSimilarShare) ++keep;
    fine.resize(keep);
  }
  for (const Fine& f : fine) {
    cellTally(cur, ref, f.d, tc);
    Candidate c;
    c.d = f.d;
    judge(c, f.bands, tc, std::max(0, -f.d), std::min(H, H - f.d), floorOverride > 0.0);
    out.push_back(c);
  }
  // The best by cells, and any that ties with it, to the row: a neighbour
  // that agrees in more cells is the place (whole pixels, never one off).
  // At most kWalk rows each way: the basins come from a look at every
  // offset, so the place is a few rows from one, and each step costs a full
  // look by cells and bands.
  double best = -1;
  for (const Candidate& c : out) best = std::max(best, c.cells);
  for (Candidate& c : out) {
    if (c.cells < best - opts_.tieCells) continue;
    for (int step : {-1, 1}) {
      for (int d = c.d + step, walked = 0; d != 0 && std::abs(d) <= dmax && walked < kWalk; d += step, ++walked) {
        cellTally(cur, ref, d, tc);
        if (tc.share() <= c.cells) break;
        bandTally(cur, ref, d, t);
        Candidate n;
        n.d = d;
        judge(n, t, tc, std::max(0, -d), std::min(H, H - d), floorOverride > 0.0);
        c = n;
      }
    }
  }
  std::sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.d < b.d; });
  out.erase(std::unique(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.d == b.d; }), out.end());
}

// High-confidence fallback for fast single-frame snap steps whose overlap is
// narrow (minOverlapRows..max(sliverRows, 128), where coarseShare's 16-row
// anchors may have too few rows or searchPair's sliver cutoff stopped short)
// (#2510). Invoked only when normal searchPair found no match; never accepts
// weak or ambiguous overlaps.
std::vector<ScrollTracker::Candidate> ScrollTracker::searchNarrowOverlap(const Signature& cur, const Signature& ref,
                                                                         int expected, bool hinted,
                                                                         double* repeatFloor) const {
  if (repeatFloor) *repeatFloor = 0.0;
  std::vector<Candidate> out;
  const int H = cur.h;
  const int sliver = sliverRows(opts_, H);
  const int minOv = opts_.minOverlapRows;
  const int narrowSpan = std::min(H / 2, std::max(sliver, 128));
  if (narrowSpan <= minOv || H <= minOv) return out;
  const int dLo = H - narrowSpan;
  const int dHi = H - minOv;
  if (dHi < dLo) return out;
  Tally t, tc;
  struct Fine {
    int d = 0;
    Tally bands;
  };
  std::vector<Fine> fine;
  const int span = dHi - dLo + 1;
  std::vector<double> scores(static_cast<size_t>(span), -1.0);
  std::vector<Tally> tallies(static_cast<size_t>(span));
  for (const int sign : {1, -1}) {
    std::fill(scores.begin(), scores.end(), -1.0);
    double maxScore = -1.0;
    for (int i = 0; i < span; ++i) {
      const int d = sign * (dLo + i);
      bandTally(cur, ref, d, t);
      if (t.rows < opts_.minEvidenceRows || int(t.infSum) < 4 * opts_.minEvidenceRows) continue;
      const double sh = t.share();
      if (sh >= opts_.coarseFloor) {
        scores[size_t(i)] = sh;
        tallies[size_t(i)] = t;
        maxScore = std::max(maxScore, sh);
      }
    }
    if (maxScore < 0.0) continue;
    // Collect local peaks (radius 4) within 0.15 of the best so repeating
    // patterns surface multiple candidates and decide() rejects them as ambiguous.
    for (int i = 0; i < span; ++i) {
      const double s = scores[size_t(i)];
      if (s < maxScore - 0.15) continue;
      bool peak = true;
      for (int j = std::max(0, i - 4); j <= std::min(span - 1, i + 4) && peak; ++j)
        if (j != i && (scores[size_t(j)] > s || (scores[size_t(j)] == s && j < i))) peak = false;
      if (peak) fine.push_back(Fine{sign * (dLo + i), tallies[size_t(i)]});
    }
  }
  if (fine.size() > 8) {
    std::sort(fine.begin(), fine.end(), [](const Fine& a, const Fine& b) { return a.bands.share() > b.bands.share(); });
    fine.resize(8);
  }
  for (const Fine& f : fine) {
    cellTally(cur, ref, f.d, tc);
    Candidate c;
    c.d = f.d;
    judge(c, f.bands, tc, std::max(0, -f.d), std::min(H, H - f.d), false, minOv);
    if (c.accepted && (c.bandsKept < 0.92 || c.cellsKept < 0.90 || repeatingMatch(cur, c))) {
      c.accepted = false;
    } else if (c.accepted && !hinted && overlapRepeats(cur, ref, c.d)) {
      if (repeatFloor) *repeatFloor = std::max(*repeatFloor, c.cells);
      c.accepted = false;
    }
    out.push_back(std::move(c));
  }
  // Refine accepted narrow candidates locally by cells within [dLo, dHi].
  for (Candidate& c : out) {
    if (!c.accepted) continue;
    const int sign = c.d > 0 ? 1 : -1;
    bool vetoed = false;
    for (int step : {-1, 1}) {
      if (vetoed) break;
      for (int d = c.d + step, walked = 0; std::abs(d) >= dLo && std::abs(d) <= dHi && (d > 0 ? 1 : -1) == sign && walked < 8;
           d += step, ++walked) {
        cellTally(cur, ref, d, tc);
        if (tc.share() <= c.cells) break;
        bandTally(cur, ref, d, t);
        Candidate n;
        n.d = d;
        judge(n, t, tc, std::max(0, -d), std::min(H, H - d), false, minOv);
        if (!n.accepted || n.bandsKept < 0.92 || n.cellsKept < 0.90 || repeatingMatch(cur, n)) break;
        if (!hinted && overlapRepeats(cur, ref, n.d)) {
          if (repeatFloor) *repeatFloor = std::max(*repeatFloor, n.cells);
          c.accepted = false;
          vetoed = true;
          break;
        }
        c = std::move(n);
      }
    }
  }
  (void)expected;
  return out;
}

// Local maxima of a coarse score above the floor, best first, a few of them,
// and none far below the best.
std::vector<int> ScrollTracker::pickPeaks(const std::vector<float>& coarse, double floor, long long center) const {
  const int n = int(coarse.size());
  std::vector<int> peaks;
  for (int i = 0; i < n; ++i) {
    const float v = coarse[size_t(i)];
    if (v < floor) continue;
    bool peak = true;
    for (int j = std::max(0, i - 3); j <= std::min(n - 1, i + 3) && peak; ++j)
      if (j != i && (coarse[size_t(j)] > v || (coarse[size_t(j)] == v && j < i))) peak = false;
    if (peak) peaks.push_back(i);
  }
  // Equal ones (content that repeats) nearest the expected place first, so
  // that the candidates the expected offset must choose between are kept.
  // In steps of 0.02, as a strict weak ordering.
  const auto peakKey = [&](int i) { return std::make_tuple(-std::lround(coarse[size_t(i)] * 50.0), std::llabs(i - center), i); };
  std::sort(peaks.begin(), peaks.end(), [&](int a, int b) { return peakKey(a) < peakKey(b); });
  if (!peaks.empty()) {
    const float best = coarse[size_t(peaks[0])];
    std::erase_if(peaks, [&](int i) { return coarse[size_t(i)] < best - 0.35f; });
  }
  // Six, and every other one about as good as the best (see searchPass).
  if (peaks.size() > 6) {
    const float best = coarse[size_t(peaks[0])];
    size_t keep = 6;
    while (keep < peaks.size() && keep < kSimilarMax && coarse[size_t(peaks[keep])] >= best - float(kSimilarShare)) ++keep;
    peaks.resize(keep);
  }
  return peaks;
}

// Per row of tiles: 0 where no cell was compared, 1 where every compared cell
// agreed, 2 where one disagreed.
std::vector<uint8_t> ScrollTracker::rowVerdicts(const Tally& cells) {
  const size_t B = size_t(std::max(1, cells.bands));
  std::vector<uint8_t> rows(cells.inf.size() / B, 0);
  for (size_t i = 0; i < cells.inf.size(); ++i)
    if (cells.inf[i]) rows[i / B] = std::max<uint8_t>(rows[i / B], cells.agree[i] < cells.inf[i] ? 2 : 1);
  return rows;
}

// Whether a verdict disagreed in most rows of tiles where it compared
// something: another part
// of a page that repeats differs in every row's number, nearly everywhere,
// while one place that changed (a caret, a spinner) is in a row or two.
bool ScrollTracker::disagreesInMostRows(const std::vector<uint8_t>& rows) {
  int compared = 0, disagreed = 0;
  for (size_t tr = 0; tr < rows.size(); ++tr) {
    if (!rows[tr]) continue;
    ++compared;
    disagreed += rows[tr] == 2;
  }
  return compared >= 2 && 2 * disagreed > compared;
}

// A playing video lowers `cells` only where the overlap still holds it: a
// look-alike over a few rows past the video scored 0.84 against 0.59 for the
// page's own step, and the frame was placed 640 rows up (#3152). So two
// candidates are compared in the rows of tiles that both could explain: how many
// tiles does only the one explain, how many only the other. The page's step
// explains nearly every tile outside the video. A look-alike leaves those out in
// which its rows differ, and has one of its own only by chance, in the video.
ScrollTracker::Explained ScrollTracker::explainedAlone(const Candidate& a, const Candidate& b) const {
  const int from = std::max({0, -a.d, -b.d}), to = std::min({height_, height_ - a.d, height_ - b.d});
  const size_t B = bandLo_.size() - 1;
  Explained n;
  for (int tr = (from + kTileRows - 1) / kTileRows; std::min(height_, (tr + 1) * kTileRows) <= to; ++tr) {
    if (tr * kTileRows >= height_) break;
    for (size_t t = size_t(tr) * B; t < (size_t(tr) + 1) * B; ++t) {
      const bool byA = explains(a.tileAgree[t], a.tileInf[t]), byB = explains(b.tileAgree[t], b.tileInf[t]);
      n.a += byA && !byB && b.tileInf[t] >= kTileCells;
      n.b += byB && !byA && a.tileInf[t] >= kTileCells;
      n.byB += byB;
      n.both += byA && byB;
      if (byA && byB) n.lessB += (a.tileInf[t] - a.tileAgree[t]) - (b.tileInf[t] - b.tileAgree[t]);
    }
  }
  return n;
}

// The candidate that explains the frame better than `pick`, if any: the best of
// those that do. A video that pans is a layer of its own and explains the tiles
// it covers, so a candidate that does no better than `pick` has no say. Nor has
// one that goes against the way the driver scrolls.
const ScrollTracker::Candidate* ScrollTracker::betterStep(const std::vector<Candidate>& cands, const Candidate& pick,
                                                          int expected, int uncertainty) const {
  const auto better = [](int mine, int theirs, int times = kBetterTimes) {
    return mine >= kBetterTiles && mine >= times * theirs;
  };
  const auto expectedAt = [&](const Candidate& c) { return std::abs(c.d - expected) <= uncertainty; };
  // The way the driver scrolls, of the last step where it expects none.
  const int way = std::abs(expected) > uncertainty ? expected : lastMove_;
  const auto goesThere = [&](const Candidate& c) { return way != 0 && (c.d > 0) == (way > 0); };
  // Tiles explained per row of the overlap, as a comparison without a division.
  const auto explainsAsMuch = [&](const Candidate& a, const Candidate& b) {
    long long tilesA = 0, tilesB = 0;
    for (size_t t = 0; t < a.tileInf.size() && t < b.tileInf.size(); ++t) {
      tilesA += explains(a.tileAgree[t], a.tileInf[t]);
      tilesB += explains(b.tileAgree[t], b.tileInf[t]);
    }
    return tilesA >= kBetterTiles && tilesA * (height_ - std::abs(b.d)) >= tilesB * (height_ - std::abs(a.d));
  };
  // By how strong the case against `pick` is: the tiles alone, the tiles with
  // the driver, or the driver where the tiles do not tell the two apart (rows
  // that repeat exactly, or one step up and one down with no rows in common).
  std::array<std::vector<const Candidate*>, 3> found;
  for (const Candidate& c : cands) {
    if (std::abs(c.d - pick.d) < kSamePlaceRows || (way != 0 && !goesThere(c) && !expectedAt(c))) continue;
    // Film grain averages out in a band, so the video's tiles seem to move with
    // the page and their cells speak against it: the acceptance is not asked,
    // only that enough of the frame moves along. Not in a sliver of overlap,
    // where the narrow look refuses what repeats.
    if (!c.accepted && (c.area < opts_.minArea || c.coverage < opts_.minRowCoverage || c.rows < opts_.minEvidenceRows ||
                        std::abs(c.d) > height_ - sliverRows(opts_, height_)))
      continue;
    const Explained n = explainedAlone(c, pick);
    // Another pane explains its own tiles, not those `pick` explains.
    if (2 * n.both < n.byB) continue;
    const bool said = expectedAt(c) && !expectedAt(pick);
    if (better(n.a, n.b)) found[0].push_back(&c);
    else if (said && better(n.a, n.b, kBetterTimesExpected)) found[1].push_back(&c);
    else if (n.b == 0 && n.lessB <= 0 && (said || (!expectedAt(pick) && way != 0 && !goesThere(pick))) && explainsAsMuch(c, pick))
      found[2].push_back(&c);
  }
  const auto strongest = std::find_if(found.begin(), found.end(), [](const auto& of) { return !of.empty(); });
  if (strongest == found.end()) return nullptr;
  for (const Candidate* a : *strongest) {
    const bool beaten = std::any_of(cands.begin(), cands.end(), [&](const Candidate& b) {
      const Explained n = explainedAlone(b, *a);
      return std::abs(b.d - a->d) >= kSamePlaceRows && better(n.a, n.b);
    });
    if (!beaten && std::all_of(strongest->begin(), strongest->end(), [&](const Candidate* b) {
          if (std::abs(a->d - b->d) < kSamePlaceRows) return true;
          const Explained n = explainedAlone(*a, *b);
          if (better(n.a, n.b)) return true;
          if (n.a < n.b) return false;
          if (expectedAt(*a) != expectedAt(*b)) return expectedAt(*a);
          if (goesThere(*a) != goesThere(*b)) return goesThere(*a);
          return std::abs(a->d) < std::abs(b->d) && a->movingTiles > b->movingTiles;
        }))
      return a;
  }
  return nullptr;
}

// The exact row of a candidate, by a vote of the tiles that either of two rows
// explains: the row at which more of a tile's cells agree. A row off, the
// page's tiles with an edge disagree; a video's have few votes. At twice the
// size all edges are on every second row, so every row is compared.
void ScrollTracker::toTheRow(const Signature& cur, const Signature& ref, Candidate& c) const {
  Tally bands, cells, best;
  const int H = height_, wide = H - sliverRows(opts_, H), from = c.d, dmax = std::max(wide, std::abs(from));
  int at = from;
  cellTally(cur, ref, from, best, 1);
  for (int i = 1; i < 2 * kSamePlaceRows - 1; ++i) {
    const int d = from + (i % 2 ? (i + 1) / 2 : -i / 2);  // the nearest first
    if (d == 0 || std::abs(d) > dmax) continue;
    cellTally(cur, ref, d, cells, 1);
    int votes = 0;
    for (size_t t = 0; t < cells.inf.size(); ++t) {
      if (cells.inf[t] < kTileCells || best.inf[t] < kTileCells) continue;
      if (!explains(cells.agree[t], cells.inf[t]) && !explains(best.agree[t], best.inf[t])) continue;
      // As shares: the two rows don't compare the same number of its cells.
      const int64_t here = int64_t(cells.agree[t]) * best.inf[t], there = int64_t(best.agree[t]) * cells.inf[t];
      votes += (here > there) - (here < there);
    }
    if (votes >= kBetterTiles) at = d, std::swap(best, cells);
  }
  if (at == from) return;
  c = Candidate{};
  c.d = at;
  bandTally(cur, ref, at, bands);
  cellTally(cur, ref, at, cells);
  judge(c, bands, cells, std::max(0, -at), std::min(H, H - at), false, std::abs(at) > wide ? opts_.minOverlapRows : -1);
}

// The decision: the choice below, unless a driver's hint is known and another
// candidate explains the frame better than the one it takes. Then only that one
// is left to it. A frame the choice refuses stays refused, and an offset listed
// for this comparison alone never changes the choice otherwise. Only with the
// pair of frames given.
int ScrollTracker::decide(std::vector<Candidate>& cands, int expected, int uncertainty, bool hinted,
                          bool* byExpectation, SkipReason* why, int* unexplainedPick, bool rejectEdgePhantom,
                          const Signature* cur, const Signature* ref) const {
  const auto extra = std::stable_partition(cands.begin(), cands.end(), [](const Candidate& c) { return !c.extra; });
  std::vector<Candidate> all(std::make_move_iterator(extra), std::make_move_iterator(cands.end()));
  cands.erase(extra, cands.end());
  const int pick = choose(cands, expected, uncertainty, hinted, byExpectation, why, unexplainedPick, rejectEdgePhantom);
  // One that agrees nearly everywhere it can has nothing that speaks against
  // it. Places found in the image are not compared: their offsets are not
  // those of a pair of frames.
  if (pick < 0 || !hinted || !cur || !ref || cands[size_t(pick)].cells >= opts_.recoverCells) return pick;
  all.insert(all.end(), cands.begin(), cands.end());
  searchByCells(*cur, *ref, expected, uncertainty, all);
  const Candidate* better = betterStep(all, cands[size_t(pick)], expected, uncertainty);
  if (!better) return pick;
  Candidate step = *better;
  toTheRow(*cur, *ref, step);
  step.accepted = true;
  step.extra = false;
  std::erase_if(cands, [&](const Candidate& c) { return c.d == step.d; });
  for (Candidate& c : cands) c.accepted = false;
  cands.push_back(std::move(step));
  *why = SkipReason::None;
  return choose(cands, expected, uncertainty, hinted, byExpectation, why, unexplainedPick, rejectEdgePhantom);
}

// The decision among the candidates: the best by cells; equal ones (content
// that repeats) are decided by the expected offset only when it singles one
// out, otherwise the frame is skipped. Returns the index, or -1.
int ScrollTracker::choose(std::vector<Candidate>& cands, int expected, int uncertainty, bool hinted,
                          bool* byExpectation, SkipReason* why, int* unexplainedPick,
                          bool rejectEdgePhantom) const {
  *byExpectation = false;
  if (unexplainedPick) *unexplainedPick = -1;
  std::vector<int> ok;
  constexpr double kEdgeConfirmed = 0.75;
  int maxInf = 0;
  for (size_t i = 0; i < cands.size(); ++i) {
    maxInf = std::max(maxInf, cands[i].informative);
    if (cands[i].accepted) ok.push_back(int(i));
  }
  // The last-lines fallback below is for a nearly full frame whose page
  // content runs out, not for a wheel step that leaves less than half a frame
  // in common. If the exact hinted sliver has too few informative rows, an
  // accepted stripe alias farther from the hint must not turn that absence of
  // evidence into a placement (#2708, consolidated #2720).
  if (hinted) {
    const auto nearHint = [&](const Candidate& c) { return std::abs(c.d - expected) <= uncertainty; };
    const bool acceptedNear =
        std::any_of(ok.begin(), ok.end(), [&](int i) { return nearHint(cands[size_t(i)]); });
    const bool acceptedFar =
        std::any_of(ok.begin(), ok.end(), [&](int i) { return !nearHint(cands[size_t(i)]); });
    const bool confirmedFar = std::any_of(ok.begin(), ok.end(), [&](int i) {
      const Candidate& c = cands[size_t(i)];
      return !nearHint(c) && c.edgeKept >= kEdgeConfirmed && c.cellsKept >= opts_.recoverCells &&
             c.coverage >= opts_.minRowCoverage;
    });
    const bool insufficientNear = std::any_of(cands.begin(), cands.end(), [&](const Candidate& c) {
      return !c.accepted && c.fewRows && nearHint(c) && 2 * std::abs(c.d) > height_;
    });
    // The #2708/#2720 failure has a weak accepted stripe alias away from the
    // hint. Do not suppress a lone final-lines match, or a separately confirmed
    // full-frame match when the source ran ahead of an imprecise wheel hint.
    if (!acceptedNear && acceptedFar && !confirmedFar && insufficientNear) {
      *why = SkipReason::NoMatch;
      return -1;
    }
  }
  // The page's last lines above a blank tail: as the page scrolls on, fewer
  // rows of it are left to compare, and a match that agrees in every lane
  // can fall short of minEvidenceRows only by its rows (13 of 16 at seed 51
  // under a header and a footer: every later frame went unmatched and the
  // capture lost the page where it simply ended, #1543's review). With at
  // least half the rows it is taken where the hint says the page is and it
  // is the only one there: the content and the driver's step agree.
  if (ok.empty() && hinted) {
    int only = -1, near = 0;
    for (size_t i = 0; i < cands.size(); ++i)
      if (cands[i].fewRows && std::abs(cands[i].d - expected) <= uncertainty) {
        only = int(i);
        ++near;
      }
    if (near == 1) {
      ok.push_back(only);
      *byExpectation = true;
    }
  }
  if (ok.empty()) {
    *why = maxInf < 4 * opts_.minEvidenceRows ? SkipReason::NoEvidence : SkipReason::NoMatch;
    return -1;
  }
  // A candidate whose kept moving bands agree mainly on one-sided textured
  // lanes whose disagreeing vertical neighbour was masked out by inclusion
  // (e.g. alternating horizontal stripes aligned against a flat interior) must
  // not outvote or tie with an edge-confirmed candidate (#2704, #2705). When
  // the frame is not mostly still (rejectEdgePhantom), also refuse phantom-only
  // picks across all decide() callers and drop weak stripe-period aliases that
  // were accepted only through the acceptBandsWithCells fallback when a strong
  // phantom was present.
  constexpr double kEdgePhantom = 0.50;
  const bool hasEdgeConfirmed = std::any_of(ok.begin(), ok.end(), [&](int i) {
    return cands[size_t(i)].edgeKept >= kEdgeConfirmed;
  });
  const bool hasStrongPhantom = std::any_of(ok.begin(), ok.end(), [&](int i) {
    const Candidate& c = cands[size_t(i)];
    return c.edgeKept < kEdgePhantom && c.bandsKept >= opts_.acceptBands && c.area >= opts_.minArea;
  });
  if (hasEdgeConfirmed || rejectEdgePhantom) {
    std::erase_if(ok, [&](int i) {
      Candidate& c = cands[size_t(i)];
      const bool drop =
          c.edgeKept < kEdgePhantom || (rejectEdgePhantom && hasStrongPhantom && c.bandsKept < opts_.acceptBands);
      if (drop) c.accepted = false;
      return drop;
    });
    if (ok.empty()) {
      *why = SkipReason::NoMatch;
      return -1;
    }
  }
  const int B = int(bandLo_.size()) - 1;
  // An exact moving-layer match covering at least half the overlap's shown
  // tiles with little else moving (area >= 0.50, other < secondLayer,
  // bandsKept >= 0.99, cellsKept >= 0.99) must not lose a clamped
  // column-rounding vote to a clearly weaker stripe alias in the same columns
  // whose whole-overlap cell agreement is no higher (c.cells <= ex.cells),
  // even when a still side column or small animated box lowers whole-overlap
  // area/cells without dropping below the rival. When a candidate also agrees
  // with the driver's scroll hint (|d - expected| <= uncertainty), an animated
  // box straddling text-column tile borders can nudge kept agreement slightly
  // below 0.99 and dilute whole-overlap cells more on a shorter overlap than on
  // a longer opposite-sign alias (#2734); allow 0.975/0.975 on-hint matches to
  // prune only off-hint same-column rivals that are > 5 pp weaker on kept
  // cells or bands, without letting an on-hint side pane prune another on-hint
  // candidate. Requiring other < secondLayer prevents a dense independent side
  // pane from pruning a slightly redrawn main page.
  std::vector<int> exactIdx;
  const auto onHint = [&](int d) { return hinted && std::abs(d - expected) <= uncertainty; };
  for (int i : ok) {
    const Candidate& c = cands[size_t(i)];
    const double minExact = onHint(c.d) ? 0.975 : 0.99;
    if (c.area >= 0.50 && c.other < opts_.secondLayer && c.bandsKept >= minExact && c.cellsKept >= minExact)
      exactIdx.push_back(i);
  }
  if (!exactIdx.empty()) {
    const auto sameCols = [&](const Candidate& a, const Candidate& b) {
      int both = 0, inA = 0, inB = 0;
      for (int k = 0; k < B; ++k) {
        bool ca = false, cb = false;
        for (size_t t = size_t(k); t < a.moving.size() && !ca; t += size_t(B)) ca = a.moving[t] == 1;
        for (size_t t = size_t(k); t < b.moving.size() && !cb; t += size_t(B)) cb = b.moving[t] == 1;
        both += ca && cb;
        inA += ca;
        inB += cb;
      }
      return inA > 0 && inB > 0 && 2 * both >= std::min(inA, inB);
    };
    std::vector<uint8_t> drop(cands.size(), 0);
    for (int i : ok) {
      Candidate& c = cands[size_t(i)];
      for (int eIdx : exactIdx) {
        if (eIdx == i) continue;
        const Candidate& ex = cands[size_t(eIdx)];
        const bool strictExact = ex.bandsKept >= 0.99 && ex.cellsKept >= 0.99;
        const bool hintBeatsOffHint = onHint(ex.d) && !onHint(c.d);
        if (((strictExact && c.cells <= ex.cells) || hintBeatsOffHint) &&
            (c.cellsKept < ex.cellsKept - 0.05 || c.bandsKept < ex.bandsKept - 0.05) && sameCols(ex, c)) {
          drop[size_t(i)] = 1;
          c.accepted = false;
          break;
        }
      }
    }
    std::erase_if(ok, [&](int i) { return drop[size_t(i)] != 0; });
  }
  // Which layer is the page. Another layer may move too: an inner scroll
  // area, a strip at a pace of its own, a header and side bars on their way
  // into place while the page scrolls.
  // 1. Layers: candidates that move mostly the same tiles are one layer at
  //    offsets that repeat its content.
  std::vector<int> layerOf(cands.size(), -1);
  int layers = 0;
  for (int i : ok) {
    for (int j : ok) {
      if (layerOf[size_t(j)] < 0 || j == i) continue;
      const std::vector<uint8_t>& a = cands[size_t(i)].moving;
      const std::vector<uint8_t>& b = cands[size_t(j)].moving;
      int both = 0;
      for (size_t t = 0; t < a.size() && t < b.size(); ++t) both += a[t] == 1 && b[t] == 1;
      if (2 * both >= std::min(cands[size_t(i)].movingTiles, cands[size_t(j)].movingTiles)) {
        layerOf[size_t(i)] = layerOf[size_t(j)];
        break;
      }
    }
    if (layerOf[size_t(i)] < 0) layerOf[size_t(i)] = layers++;
  }
  // 2. Per column (band), the layer whose tiles span the most of the
  //    column's height (from the first moving tile to the last, as a share
  //    of the overlap) holds it: the page reaches above and below an inner
  //    box however sparse it is there, side bars are narrower than the page,
  //    a header that moves is a row or two of each column. The page is the
  //    layer that holds the most columns; ties go to the larger area.
  std::vector<int> held(size_t(layers), 0);
  std::vector<double> area(static_cast<size_t>(layers), 0.0), extent(static_cast<size_t>(layers));
  std::vector<uint8_t> spans(size_t(layers) * size_t(B), 0);  // per layer and column: over a quarter of its height
  for (int i : ok) area[size_t(layerOf[size_t(i)])] = std::max(area[size_t(layerOf[size_t(i)])], cands[size_t(i)].area);
  for (int k = 0; k < B; ++k) {
    std::fill(extent.begin(), extent.end(), 0.0);
    for (int i : ok) {
      // Segments of the column between tiles that disagree with the layer
      // (they show something that does not move with it): within each, the
      // rows from the first moving tile to the last; blank tiles neither
      // count nor interrupt, a single moving tile is no segment.
      const std::vector<uint8_t>& m = cands[size_t(i)].moving;
      int span = 0, first = -1, last = -1, count = 0;
      const auto close = [&] {
        if (count >= 2) span += last - first + 1;
        first = last = -1;
        count = 0;
      };
      for (size_t t = size_t(k), r = 0; t < m.size(); t += size_t(B), ++r) {
        if (m[t] == 2) {
          close();
        } else if (m[t] == 1) {
          if (first < 0) first = int(r);
          last = int(r);
          ++count;
        }
      }
      close();
      const int overlapRows = std::max(1, (height_ - std::abs(cands[size_t(i)].d)) / kTileRows);
      const double share = std::min(1.0, double(span) / overlapRows);
      double& e = extent[size_t(layerOf[size_t(i)])];
      e = std::max(e, share >= 0.25 ? share : 0.0);
    }
    for (int l = 0; l < layers; ++l) spans[size_t(l) * size_t(B) + size_t(k)] = extent[size_t(l)] > 0;
    const double most = *std::max_element(extent.begin(), extent.end());
    if (most > 0)
      for (int l = 0; l < layers; ++l) held[size_t(l)] += extent[size_t(l)] >= most;
  }
  int page = 0;
  for (int l = 1; l < layers; ++l)
    if (held[size_t(l)] > held[size_t(page)] || (held[size_t(l)] == held[size_t(page)] && area[size_t(l)] > area[size_t(page)]))
      page = l;
  // The page keeps the pace it had: when exactly one layer continues the
  // last movement and the columns' layer does not come near it, the one that
  // continues is the page, whatever the columns say (an inner box as wide as
  // the article, with sparse text above and below it, or a code block that
  // scrolled on its own and then with the page). A smooth scroll changes
  // pace by half from frame to frame; a side bar on its way into place moves
  // by part of the page's step, which may happen to be near the last one.
  if (layers > 1 && lastMove_ != 0) {
    const int near = std::max(8, std::abs(lastMove_) / 5), far = std::max(8, std::abs(lastMove_) / 2);
    int consistent = -1, count = 0;
    bool columnsNear = false;
    std::vector<uint8_t> seen(size_t(layers), 0);
    for (int i : ok) {
      const int l = layerOf[size_t(i)];
      if (l == page && std::abs(cands[size_t(i)].d - lastMove_) <= far) columnsNear = true;
      if (seen[size_t(l)] || std::abs(cands[size_t(i)].d - lastMove_) > near) continue;
      seen[size_t(l)] = 1;
      consistent = l;
      ++count;
    }
    if (count == 1 && !columnsNear) page = consistent;
  }
  // Something that sticks stops short of the page's step in the frame in which
  // it reaches its place. So a layer that moved further the same way is the
  // page, where it is the wider one and the layer taken does not span most of
  // its columns too (a header is in them, but only a little of their height;
  // a page around or beside an inner box spans them). A header and side bars
  // run the whole height, so they can hold more columns than an article with
  // a blank stretch, and their step may lie nearer to the last one (MDN: 11
  // columns against 10, #2819).
  if (layers > 1) {
    const auto top = [&](int l) {
      int t = -1;
      for (int i : ok)
        if (layerOf[size_t(i)] == l && (t < 0 || cands[size_t(i)].cells > cands[size_t(t)].cells)) t = i;
      return t;
    };
    const auto movedTiles = [&](const Candidate& c, int k) {
      int n = 0;
      for (size_t t = size_t(k); t < c.moving.size(); t += size_t(B)) n += c.moving[t] == 1;
      return n;
    };
    const Candidate& taken = cands[size_t(top(page))];
    int further = -1;
    for (int l = 0; l < layers; ++l) {
      // Content that repeats fits at several offsets: all must be further.
      if (l == page || taken.d == 0 || std::any_of(ok.begin(), ok.end(), [&](int i) {
            const int d = cands[size_t(i)].d;
            return layerOf[size_t(i)] == l && ((d > 0) != (taken.d > 0) || std::abs(d) <= std::abs(taken.d));
          }))
        continue;
      const Candidate& c = cands[size_t(top(l))];
      int wider = 0, columns = 0, shared = 0;
      for (int k = 0; k < B; ++k) {
        const int moved = movedTiles(c, k), takenMoved = movedTiles(taken, k);
        wider += (moved > takenMoved) - (takenMoved > moved);
        columns += moved > 1;
        shared += moved > 1 && spans[size_t(page) * size_t(B) + size_t(k)];
      }
      if (wider > 0 && 2 * shared < columns && (further < 0 || area[size_t(l)] > area[size_t(further)])) further = l;
    }
    if (further >= 0) page = further;
  }
  // The page's layer must explain the frame: tiles that neither move with
  // any layer found nor stood still (a page further away than the frame is
  // tall shows nothing of the last one; a column that sticks may still match)
  // must not outnumber its own moving tiles.
  {
    int best = -1;
    for (int i : ok)
      if (layerOf[size_t(i)] == page && (best < 0 || cands[size_t(i)].movingTiles > cands[size_t(best)].movingTiles)) best = i;
    const std::vector<uint8_t>& m = cands[size_t(best)].moving;
    int shown = 0, unexplained = 0;
    for (size_t t = 0; t < m.size(); ++t) {
      if (m[t] == 0) continue;
      ++shown;
      if (m[t] != 2 || stillTile(t)) continue;
      bool explained = false;
      for (int i : ok) explained |= t < cands[size_t(i)].moving.size() && cands[size_t(i)].moving[t] == 1;
      unexplained += !explained;
    }
    if (unexplained > cands[size_t(best)].movingTiles && 5 * unexplained >= 2 * shown) {
      // Boundary 32-row tiles containing both static text and a playing video
      // edge can lower cellsKept below recoverCells (0.95) even when every
      // static row matches exactly; 0.80 still rejects weak matches (#1537).
      if (unexplainedPick && cands[size_t(best)].cellsKept >= 0.80 &&
          cands[size_t(best)].coverage >= opts_.minRowCoverage) {
        // Report only if there is no tied rival offset in the page's layer.
        bool rival = false;
        for (int i : ok)
          if (i != best && layerOf[size_t(i)] == page && std::abs(cands[size_t(i)].d - cands[size_t(best)].d) >= kSamePlaceRows &&
              cands[size_t(i)].cells >= cands[size_t(best)].cells - opts_.tieCells)
            rival = true;
        if (!rival) *unexplainedPick = best;
      }
      *why = SkipReason::NoMatch;
      return -1;
    }
  }
  // 3. Within the page's layer, cells decide; then the expected offset.
  std::erase_if(ok, [&](int i) { return layerOf[size_t(i)] != page; });
  std::sort(ok.begin(), ok.end(), [&](int a, int b) { return cands[size_t(a)].cells > cands[size_t(b)].cells; });
  const double best = cands[size_t(ok[0])].cells;
  std::vector<int> tied;
  for (int i : ok)
    if (cands[size_t(i)].cells >= best - opts_.tieCells) tied.push_back(i);
  if (tied.size() == 1) return tied[0];
  // Content repeats: the nearest to the expected offset, if no other is near it.
  std::sort(tied.begin(), tied.end(), [&](int a, int b) {
    return std::abs(cands[size_t(a)].d - expected) < std::abs(cands[size_t(b)].d - expected);
  });
  const int first = std::abs(cands[size_t(tied[0])].d - expected);
  const int second = std::abs(cands[size_t(tied[1])].d - expected);
  // Without the driver's hint the expectation is the last movement, which
  // says something only about the very next frame.
  const bool expectation = hinted || framesSincePlaced_ == 1;
  if (expectation && first <= uncertainty && second > uncertainty && second > 2 * first) {
    // The expected offset chooses among equals only. On a page that repeats
    // (rows alike but for their numbers) a place a period away disagrees in
    // just the few cells that tell the rows apart and ties with the page's
    // place under tieCells, and a hint late by the browser's start, or ahead
    // of it, lies nearer the look-alike: repeat.html in Firefox at 100% put
    // a frame 400 rows off at 0.993 of its cells while the true place agreed
    // in all (#2708). Such a look-alike disagrees in most rows it compares
    // (in each row's number); the page's own place under something that
    // changes (a spinner, a caret) disagrees only there, and stays the
    // nearest's to take. So the nearest is not taken when it disagrees in
    // most rows and a tied place agrees in every cell. After skipped frames
    // only a place that agrees in every cell is taken: the page may have gone
    // past what the image holds, where every place is a look-alike and some
    // differ in only a few rows (a frame 1,584 rows on was found again 1,200
    // rows short at 0.986, another 2,400 short at 0.998). The frame is
    // refused; the exact one is not taken instead either, as the hint did
    // not choose it.
    const Candidate& nearest = cands[size_t(tied[0])];
    if (nearest.cells < 1.0 &&
        (skipRun_ > 0 || (disagreesInMostRows(nearest.rowVerdicts) &&
                          std::any_of(tied.begin(), tied.end(), [&](int i) { return cands[size_t(i)].cells >= 1.0; })))) {
      *why = SkipReason::Ambiguous;
      return -1;
    }
    *byExpectation = true;
    return tied[0];
  }
  *why = SkipReason::Ambiguous;
  return -1;
}

// Bands of the frame placed at pos against the store's rows.
void ScrollTracker::storeBandTally(const Signature& cur, long long pos, int rowStep, Tally& t) const {
  const int H = cur.h, B = cur.bands;
  t.clear(B, H);
  const unsigned tol = unsigned(bandTol_);
  for (int y = 0; y < H; y += rowStep) {
    const long long p = pos + y;
    if (!store_->has(p)) continue;
    const uint16_t* sv = store_->validRow(p);
    const uint16_t* sb = store_->bandRow(p);
    const uint16_t* a = cur.bandRow(y);
    const uint16_t* ta = cur.bandTexRow(y);
    const uint16_t* st = store_->texRow(p);
    const uint16_t* inc = &bandIncl_[size_t(y) * B];
    const uint16_t* pa = &bandPinned16_[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * B];
    const bool hasUp = y > 0 && store_->has(p - 1);
    const bool hasDn = y + 1 < H && store_->has(p + 1);
    const uint16_t* aUp = hasUp ? cur.bandRow(y - 1) : nullptr;
    const uint16_t* sbUp = hasUp ? store_->bandRow(p - 1) : nullptr;
    const uint16_t* svUp = hasUp ? store_->validRow(p - 1) : nullptr;
    const uint16_t* incUp = hasUp ? &bandIncl_[size_t(y - 1) * B] : nullptr;
    const uint16_t* aDn = hasDn ? cur.bandRow(y + 1) : nullptr;
    const uint16_t* sbDn = hasDn ? store_->bandRow(p + 1) : nullptr;
    const uint16_t* svDn = hasDn ? store_->validRow(p + 1) : nullptr;
    const uint16_t* incDn = hasDn ? &bandIncl_[size_t(y + 1) * B] : nullptr;
    uint16_t* tA = &t.agree[size_t(y / kTileRows) * B];
    uint16_t* tI = &t.inf[size_t(y / kTileRows) * B];
    uint16_t* tE = &t.edgeAgree[size_t(y / kTileRows) * B];
    unsigned rowAgree = 0, rowInf = 0, rowTex = 0;
    for (int k = 0; k < B; ++k) {
      const unsigned use = unsigned(ta[k] | st[k]) & sv[k] & inc[k];
      const unsigned ok = use & unsigned(absDiff(a[k], sb[k]) <= tol);
      unsigned edgeOk = ok;
      if (ok && !(ta[k] & st[k])) {
        const bool upBad = hasUp && !incUp[k] && svUp[k] && absDiff(aUp[k], sbUp[k]) > tol;
        const bool dnBad = hasDn && !incDn[k] && svDn[k] && absDiff(aDn[k], sbDn[k]) > tol;
        edgeOk = unsigned(!(upBad || dnBad));
      }
      tI[k] = uint16_t(tI[k] + use);
      tA[k] = uint16_t(tA[k] + ok);
      tE[k] = uint16_t(tE[k] + edgeOk);
      rowAgree += ok;
      rowInf += use;
      rowTex += unsigned(ta[k]) & unsigned(!pa[k]) & sv[k];
    }
    t.agreeSum += rowAgree;
    t.infSum += rowInf;
    t.rows += rowAgree >= 2;
    t.texturedRows += rowTex >= 2;
  }
}

// The coarse look at a position in the image: bands against the store over
// every 16th row, the first half before it is given up.
double ScrollTracker::storeCoarseShare(const Signature& cur, long long pos, double abortBelow) const {
  const int B = cur.bands;
  const unsigned tol = unsigned(bandTol_);
  unsigned agree = 0, inf = 0;
  int used = 0;
  for (int y : anchors_) {
    const long long p = pos + y;
    if (!store_->has(p)) continue;
    lanes(cur.bandRow(y), store_->bandRow(p), cur.bandTexRow(y), store_->texRow(p), &bandIncl_[size_t(y) * B],
          store_->validRow(p), B, tol, agree, inf);
    ++used;
    // A position whose first anchors agree on less than half the floor is
    // given up early (the page's own place agrees on nearly all of them).
    if (used == 6 && inf >= 12 && 2.0 * agree < abortBelow * inf) break;
    if ((used == 16 || used == 40) && inf >= 32 && double(agree) / inf < abortBelow) break;
    if (used == 64) break;
  }
  return inf >= 16 ? double(agree) / inf : 0.0;
}

// The cell signatures of the canvas's written rows [from, from + n), read
// back and computed the same way as a frame's (have: 0 where not written).
void ScrollTracker::storeCellSigs(long long from, int n, std::vector<uint16_t>& sigs, std::vector<uint8_t>& have) const {
  const int C = cells_, P = opts_.cellPx;
  sigs.assign(size_t(n) * C, 0);
  have.assign(size_t(n), 0);
  std::vector<uint8_t> row(size_t(width_) * 4);
  for (int i = 0; i < n; ++i) {
    const long long p = from + i;
    if (!store_->has(p) || !canvas_.readRow(p, row.data())) continue;
    have[size_t(i)] = 1;
    uint16_t* sig = &sigs[size_t(i) * C];
    int c = cellLo_;
#if defined(__SSE2__)
    if (P == 8 && c < std::min(cellHi_, width_ / P)) {
      const int whole = std::min(cellHi_, width_ / P);
      cellSums8(row.data() + size_t(c) * 32, whole - c, sig + c);
      c = whole;
    }
#endif
    for (; c < cellHi_; ++c) {
      const int x0 = c * P, x1 = std::min(width_, x0 + P);
      unsigned sum = 0;
      for (int x = x0; x < x1; ++x) sum += unsigned(row[4 * x]) + 2u * row[4 * x + 1] + row[4 * x + 2];
      sig[c] = uint16_t(sum * 16u / unsigned(x1 - x0));
    }
  }
}

// Cells of the frame placed at pos against the canvas's written rows, from
// signatures of the rows [from, from + n) computed once (storeCellSigs).
void ScrollTracker::storeCellTally(const Signature& cur, long long pos, const std::vector<uint16_t>& sigs,
                                   const std::vector<uint8_t>& have, long long from, Tally& t) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  t.clear(B, H);
  const unsigned tol = unsigned(opts_.cellTolerance);
  const long long n = (long long)have.size();
  for (int y = 0; y < H; ++y) {
    const long long p = pos + y;
    if (p < from || p >= from + n || !have[size_t(p - from)]) continue;
    const uint16_t* sig = &sigs[size_t(p - from) * C];
    const uint16_t* a = cur.cellRow(y);
    const uint16_t* ta = cur.cellTexRow(y);
    const uint16_t* inc = &cellIncl_[size_t(y) * C];
    uint16_t* tA = &t.agree[size_t(y / kTileRows) * B];
    uint16_t* tI = &t.inf[size_t(y / kTileRows) * B];
    const uint8_t* sd = store_->has(p) ? store_->dynRow(p) : nullptr;
    for (int k = 0; k < B; ++k) {
      if (sd && sd[k]) continue;
      for (int c = cur.bandLo[k]; c < cur.bandLo[k + 1]; ++c) {
        if (store_->level(p, c) == 0 || !inc[c] || !ta[c]) continue;
        const unsigned ok = absDiff(a[c], sig[size_t(c)]) <= tol;
        ++tI[k];
        tA[k] = uint16_t(tA[k] + ok);
        ++t.infSum;
        t.agreeSum += ok;
      }
    }
  }
}

// The rows a frame placed at pos shares with the image must agree with it
// (the second opinion after the pair: wayscrollshot's check against the
// long image). Dynamic bands (such as playing video) are excluded here.
bool ScrollTracker::contradicted(const Signature& cur, long long pos, double keepShare) const {
  Tally t;
  storeBandTally(cur, pos, 1, t);
  // By area: dense text in a box that moved on its own must not outvote a
  // sparser page.
  int kept = 0, shown = 0;
  const int B = cur.bands;
  int tileRows = 0;
  for (size_t i = 0; i < t.inf.size(); ++i) {
    if (t.inf[i] < 2) continue;
    ++shown;
    kept += t.keptTile(i);
  }
  for (size_t r = 0; r * size_t(B) < t.inf.size(); ++r)
    for (int k = 0; k < B; ++k)
      if (t.inf[r * size_t(B) + size_t(k)] >= 2) {
        ++tileRows;
        break;
      }
  // Over a third of the frame's rows at least, as a place found again: a
  // sliver of the image at the frame's top (the first frames' cells still
  // wait to be written) under something that has just appeared there (a
  // header that sticks once the page moved) says nothing about the place.
  return shown >= 16 && 3 * tileRows * kTileRows >= cur.h && double(kept) / shown < keepShare;
}

// A slight scale change can hide a short step from the band search.
// Register the leading strip in both directions, including every neighbour
// and every repeat. The opposite end must identify the very same step
// after vertical averaging. A picture stretched by a full row gives two
// different answers; choosing either one would be a guess.
int ScrollTracker::diagramStep(const Signature& cur, const Signature& ref) const {
  const int H = cur.h, C = cellHi_ - cellLo_;
  if (H < 192 || C < 32 || lastPos_ + H != bottom_ || hasDyn_) return 0;
  for (size_t i = 0; i < closed_.size(); ++i)
    if (closed_[i] || excl_[i] || exclRef_[i]) return 0;

  // Compare 64 sums of seven rows at the trailing edge.
  // Keep the leading strip sharp: at that edge the two renderings must
  // already be close without filtering.
  const auto locate = [&](const Signature& a, int start, const Signature& b, bool smooth) {
    const int rows = smooth ? 64 : 32, span = smooth ? 7 : 1;
    const long long scale = 1LL * C * rows * span;
    const long long limit = scale * opts_.cellTolerance / 2;
    long long best = 2 * limit, second = best;
    int at = -1;
    for (int j = 0; j <= H - rows - span + 1; ++j) {
      long long error = 0;
      for (int y = 0; y < rows && error < second; ++y) {
        const auto* p = a.cellRow(start + y);
        const auto* q = b.cellRow(j + y);
        for (int x = cellLo_; x < cellHi_; ++x) {
          int delta = int(p[x]) - q[x];
          for (int k = 1; k < span; ++k) delta += int(p[k * cur.cells + x]) - q[k * cur.cells + x];
          error += std::abs(delta);
        }
      }
      if (error < best) {
        second = best;
        best = error;
        at = j;
      } else second = std::min(second, error);
    }
    if (best > limit || second - best < scale * opts_.cellTolerance / 12 ||
        (smooth ? 6 * best >= 5 * second : 2 * best >= second)) return -1;
    return at;
  };
  const int d = locate(cur, 0, ref, false);
  if (d <= 0 || d > H / 4 || locate(ref, d, cur, false) != 0) return 0;
  const int end = H - (64 + 7 - 1);
  if (locate(ref, end, cur, true) != end - d || locate(cur, end - d, ref, true) != end) return 0;

  // The two strips cannot vouch for an unrelated panel in between.
  // Check every voting column in each block, including the last partial
  // block. Compare cell brightness and the sampled RGB channels separately.
  const int overlap = H - d;
  std::vector<std::array<long long, 3>> costs(size_t((overlap - 7 + kTileRows - 1) / kTileRows));
  for (int x = cellLo_; x < cellHi_; ++x) {
    std::array<int, 4> sum{}, error{};
    const auto add = [&](int y, int sign) {
      sum[0] += sign * (int(cur.cellRow(y)[x]) - ref.cellRow(y + d)[x]);
      const uint32_t a = cur.sampleRow(y)[x], b = ref.sampleRow(y + d)[x];
      for (int k = 0; k < 3; ++k)
        sum[k + 1] += sign * 64 * (int((a >> (8 * k)) & 255) - int((b >> (8 * k)) & 255));
    };
    int count = 0;
    for (int y = 0; y < overlap; ++y) {
      add(y, 1);
      if (y < 6) continue;
      if (y >= 7) add(y - 7, -1);
      for (int k = 0; k < 4; ++k) error[k] += std::abs(sum[k]);
      if (y + 1 < overlap) {
        auto& block = costs[size_t((y - 6) / kTileRows)];
        const int z = y + d;
        block[0] += std::abs(sum[0]);
        block[1] += std::abs(sum[0] + ref.cellRow(z)[x] - ref.cellRow(z - 7)[x]);
        block[2] += std::abs(sum[0] + ref.cellRow(z - 6)[x] - ref.cellRow(z + 1)[x]);
      }
      if (++count == kTileRows || y + 1 == overlap) {
        for (int e : error)
          if (e > 7 * count * opts_.cellTolerance) return 0;
        count = 0;
        error.fill(0);
      }
    }
  }

  // A locally shifted panel must not borrow the rest of the page's vote.
  for (const auto& block : costs)
    if (block[0] >= std::min(block[1], block[2])) return 0;

  // Independent colour detail at vertical edges must travel with the
  // strip. A mean alone cannot distinguish different rows in a table.
  int anchors = 0, first = H, last = -1;
  for (int y = 1; y < H - d; ++y) {
    int lo = cellHi_, hi = -1, count = 0;
    for (int x = cellLo_; x < cellHi_; ++x) {
      const uint32_t p = cur.sampleRow(y)[x], q = ref.sampleRow(y + d)[x];
      const auto distance = [](uint32_t a, uint32_t b) {
        return std::max({absDiff(a & 255, b & 255), absDiff((a >> 8) & 255, (b >> 8) & 255),
                         absDiff(a >> 16, b >> 16)});
      };
      if (distance(p, q) > 2 || distance(p, cur.sampleRow(y - 1)[x]) <= 20 ||
          distance(q, ref.sampleRow(y + d - 1)[x]) <= 20) continue;
      const auto [blue, green, red] = std::tuple{p & 255, (p >> 8) & 255, p >> 16};
      if (std::max({blue, green, red}) - std::min({blue, green, red}) < 16) continue;
      lo = std::min(lo, x);
      hi = x;
      ++count;
    }
    if (count >= 4 && 4 * (hi - lo) >= C) {
      ++anchors;
      first = std::min(first, y);
      last = y;
    }
  }
  return anchors >= opts_.minEvidenceRows && last - first >= H / 10 ? d : 0;
}

// The normal search must have found the step. Verify it independently on
// unchanged detail (e.g. an illustration between paragraphs), before
// attributing disagreement to redrawn text or a resampled diagram.
bool ScrollTracker::verifiedRedraw(const FrameView& frame, const Signature& cur, const Signature& ref, const Candidate& c) const {
  const int d = c.d, H = cur.h, C = cur.cells;
  // A fast wheel step may leave only the last paragraph and the top of
  // the diagram in common. Only consider that shorter overlap on a new
  // stretch of page, with broad agreement and no obscured voting cells.
  const bool fast = d > H / 4;
  if (fast && (d > 3LL * H / 4 || lastPos_ + H != bottom_ || c.area < 0.90 ||
               c.coverage < 1.0 || c.cells < 0.75 || c.bands < 0.75)) return false;
  if (d <= 0 || c.rows < opts_.minEvidenceRows || c.area < 0.5 || c.coverage < 0.8 ||
      c.cells < 0.55 || c.bands < 0.5 || repeatingMatch(cur, c)) return false;
  // Use the page between the established stationary bars. The boundary
  // block can contain pixels from both the bar and the document.
  std::vector<uint8_t> chrome;
  strictRows(chrome);
  std::vector<int> bandOfCell(size_t(C), 0);
  for (int k = 0; k < cur.bands; ++k)
    for (int x = cur.bandLo[size_t(k)]; x < cur.bandLo[size_t(k) + 1]; ++x) bandOfCell[size_t(x)] = k;
  const auto visible = [&](int y, int x) {
    const size_t a = size_t(y / opts_.blockRows) * C + x;
    const size_t b = size_t((y + d) / opts_.blockRows) * C + x;
    return !chrome[a / C] && !chrome[b / C] && !closed16_[a] && !closed16_[b] && !exclRef_[b] &&
           !(hasDyn_ && store_->isDyn(lastPos_ + y + d, bandOfCell[size_t(x)]));
  };
  int anchors = 0, first = H, last = -1, probes = 0;
  const int required = fast ? 2 * opts_.minEvidenceRows : opts_.minEvidenceRows;
  int exactRows = 0;
  int inf = 0, strict = 0, loose = 0, flips = 0, edges = 0, plain = 0, same = 0;
  std::vector<int> cols;
  for (int y = 1; y < H - d; ++y) {
    cols.clear();
    bool exact = true;
    for (int x = cellLo_; x < cellHi_; ++x) {
      if (!visible(y, x)) {
        if (fast) return false;
        continue;
      }
      const int z = y + d;
      const auto a = cur.cellRow(y)[x], b = ref.cellRow(z)[x];
      const unsigned diff = absDiff(a, b);
      if (diff || cur.sampleRow(y)[x] != ref.sampleRow(z)[x]) exact = false;
      if (!(cur.cellTexRow(y)[x] | ref.cellTexRow(z)[x])) {
        ++plain;
        same += diff <= unsigned(opts_.cellTolerance);
        continue;
      }
      ++inf;
      strict += diff <= unsigned(opts_.cellTolerance);
      loose += diff <= 2 * unsigned(opts_.cellTolerance);
      if (diff == 0 && cur.sampleRow(y)[x] == ref.sampleRow(z)[x] && visible(y - 1, x) &&
          absDiff(a, cur.cellRow(y - 1)[x]) > unsigned(opts_.cellTexture) &&
          cur.cellRow(y - 1)[x] == ref.cellRow(z - 1)[x] && cur.sampleRow(y - 1)[x] == ref.sampleRow(z - 1)[x])
        cols.push_back(x);
      // An LCD glyph has a blue fringe on the side where green rises
      // to the right, and red where it falls. Count only samples that
      // changed from near-neutral, and check against both adjacent pixels.
      const int ix = x * opts_.cellPx + opts_.cellPx / 2;
      if (opts_.cellPx < 3 || ix <= 0 || ix + 1 >= width_) continue;
      const uint8_t* p = frame.row(y) + 4 * ix;
      const uint32_t old = ref.sampleRow(z)[x];
      if (std::abs(p[0] - p[2]) > 32 && std::abs(int(old & 255) - int((old >> 16) & 255)) < 24) {
        ++flips;
        edges += (p[0] - p[2]) * (p[5] - p[-3]) > 0;
      }
    }
    // Several exact two-row changes spread across the page make one
    // landmark. Bound the number of full-height searches on a near-repeat.
    if (cols.size() < 4 || 4 * (cols.back() - cols.front()) < cellHi_ - cellLo_) continue;
    if (exact) ++exactRows;
    // For a long step every landmark must itself be an intact row.
    if (fast && !exact) continue;
    if (anchors >= required && (last - first >= H / 10 || y - first < H / 10)) continue;
    if (++probes > 4 * opts_.minEvidenceRows) return false;
    // Check every row in both pictures, including neighbours and repeats
    // that did not survive the coarse search.
    const auto unique = [&](const Signature& s, int row) {
      for (int i = 1; i < H; ++i) {
        if (i == row) continue;
        if (std::all_of(cols.begin(), cols.end(), [&](int x) {
              return s.cellRow(i)[x] == cur.cellRow(y)[x] && s.cellRow(i - 1)[x] == cur.cellRow(y - 1)[x];
            })) return false;
      }
      return true;
    };
    if (unique(cur, y) && unique(ref, y + d)) {
      first = std::min(first, y);
      last = y;
      ++anchors;
    }
  }
  if (anchors < required || last - first < H / 10 || inf < 256 || same < opts_.stillShare * plain)
    return false;
  if (!fast && strict >= 0.70 * inf && loose >= opts_.stillShare * inf && flips >= 0.20 * inf && edges >= 0.95 * flips)
    return true;

  // Firefox can switch filters on a scaled diagram as scrolling starts.
  // Require unchanged textured rows outside it. Inside it the differences
  // must run both ways and cancel locally at this exact offset. A similar
  // picture shifted by a row must not borrow the unchanged text's vote.
  if (fast) {
    if (6LL * exactRows < H - d || strict < 0.80 * inf || same != plain) return false;
  } else if (exactRows < H / 10) return false;
  int sampled = 0, smooth = 0, above = 0, below = 0, brighter = 0, darker = 0;
  const auto limit = 7LL * opts_.cellTolerance;
  for (int y = 4; y + d + 4 < H; ++y) {
    const int z = y + d;
    for (int x = cellLo_; x < cellHi_; ++x) {
      const int delta = int(cur.cellRow(y)[x]) - ref.cellRow(z)[x];
      if (!delta || !(cur.cellTexRow(y)[x] | ref.cellTexRow(z)[x])) continue;
      bool clear = true;
      for (int i = -4; i <= 4; ++i) {
        if (!visible(y + i, x)) { clear = false; break; }
      }
      if (!clear) continue;
      int sum = 0;
      for (int i = -3; i <= 3; ++i) sum += int(cur.cellRow(y + i)[x]) - ref.cellRow(z + i)[x];
      ++sampled;
      smooth += std::abs(sum) <= limit;
      above += std::abs(sum + ref.cellRow(z + 3)[x] - ref.cellRow(z - 4)[x]) <= limit;
      below += std::abs(sum + ref.cellRow(z - 3)[x] - ref.cellRow(z + 4)[x]) <= limit;
      brighter += delta > opts_.cellTolerance;
      darker += -delta > opts_.cellTolerance;
    }
  }
  return sampled >= 256 && sampled >= inf / 5 && smooth >= (fast ? 0.99 : 0.90) * sampled &&
         std::max(above, below) < smooth - sampled / 5 && std::min(brighter, darker) > sampled / 10;
}

// The share of textured cells outside what is pinned, excluded or dynamic,
// over the whole overlap, that agree between the frame and the reference at d
// (the still lanes included).
double ScrollTracker::wholeCells(const Signature& cur, const Signature& ref, int d, double* rowsDiffer) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  const unsigned tol = unsigned(opts_.cellTolerance);
  unsigned agree = 0, inf = 0;
  int compared = 0, differing = 0;
  unsigned rowAgree = 0, rowInf = 0;
  const int first = std::max(0, -d), end = std::min(H, H - d);
  for (int y = first; y < end; ++y) {
    const uint16_t* pa = &closed16_[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * C];
    const uint16_t* pb = &closed16_[size_t(std::min((y + d) / opts_.blockRows, blockRowCount_ - 1)) * C];
    const uint16_t *a = cur.cellRow(y), *b = ref.cellRow(y + d), *ta = cur.cellTexRow(y), *tb = ref.cellTexRow(y + d);
    const long long p = lastPos_ + y + d;
    const uint8_t* sd = store_->has(p) ? store_->dynRow(p) : nullptr;
    const bool lit = inFront(cur, y) || inFront(ref, y + d);
    for (int k = 0; k < B; ++k) {
      if (lit || (sd && sd[k])) continue;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        if (pa[c] || pb[c] || !(ta[c] | tb[c])) continue;
        ++inf;
        agree += absDiff(a[c], b[c]) <= tol;
      }
    }
    if ((y - first + 1) % kTileRows == 0 || y + 1 == end) {
      compared += inf > rowInf;
      differing += inf - agree > rowInf - rowAgree;
      rowAgree = agree;
      rowInf = inf;
    }
  }
  if (rowsDiffer) *rowsDiffer = compared ? double(differing) / compared : 0.0;
  return inf ? double(agree) / inf : 0.0;
}

// How well rows [y0, y1) of a frame repeat elsewhere in it: the best share
// of agreeing bands between those rows and the rows s above or below them,
// over shifts of a sliver or more (textured lanes, what is pinned left out,
// every second row).
double ScrollTracker::selfRepeat(const Signature& sig, int y0, int y1, long long sigPos, const Candidate* moved,
                                 int shift) const {
  const int H = sig.h, B = sig.bands, far = sliverRows(opts_, H);
  const unsigned tol = unsigned(bandTol_);
  y0 = std::clamp(y0, 0, H);
  y1 = std::clamp(y1, y0, H);
  // What is open in each row, and of the rows asked for, what moved.
  std::vector<uint16_t> open(size_t(H) * size_t(B), 0), asked(open.size(), 0);
  for (int y = 0; y < H; ++y) {
    if (inFront(sig, y)) continue;
    const uint16_t* pin = &bandPinned16_[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * B];
    const uint8_t* dyn = hasDyn_ && store_->has(sigPos + y) ? store_->dynRow(sigPos + y) : nullptr;
    const uint8_t* mv = moved && y >= y0 && y < y1 ? &moved->moving[size_t((y - shift) / kTileRows) * B] : nullptr;
    for (int k = 0; k < B; ++k) {
      const size_t at = size_t(y) * size_t(B) + size_t(k);
      open[at] = !pin[k] && !(dyn && dyn[k]);
      asked[at] = open[at] && !(mv && mv[k] != 1);
    }
  }
  double best = 0;
  for (int s = far; s < H; ++s)
    for (const int dir : {-1, 1}) {
      unsigned agree = 0, inf = 0;
      for (int y = y0; y < y1; y += 2) {
        const int z = y + dir * s;
        if (z >= 0 && z < H)
          lanes(sig.bandRow(y), sig.bandRow(z), sig.bandTexRow(y), sig.bandTexRow(z), &asked[size_t(y) * size_t(B)],
                &open[size_t(z) * size_t(B)], B, tol, agree, inf);
      }
      if (inf >= unsigned(2 * opts_.minEvidenceRows)) best = std::max(best, double(agree) / inf);
    }
  return best;
}

// True when the tiles marked moving in `c` repeat vertically within `cur` at
// some small shift s in [6, 48] at the cell level (e.g. Venetian blinds or
// repeating table rows), so a low-area or narrow-overlap match on those tiles
// alone could lock onto the wrong period (#2510).
bool ScrollTracker::repeatingMatch(const Signature& cur, const Candidate& c) const {
  const int H = cur.h, B = cur.bands;
  const unsigned tol = unsigned(opts_.cellTolerance);
  for (int s = 6; s <= 48; s += 2) {
    const int s2 = s / 2;
    const int s3 = std::max(2, s / 3);
    unsigned agree = 0, inf = 0;
    for (int y = 0; y + s < H; y += 2) {
      const size_t t0 = size_t(y / kTileRows) * size_t(B);
      const size_t t1 = size_t((y + s) / kTileRows) * size_t(B);
      const uint16_t *ca = cur.cellRow(y), *cb = cur.cellRow(y + s);
      const uint16_t *cm2 = cur.cellRow(y + s2), *cm3 = cur.cellRow(y + s3);
      const uint16_t *ta = cur.cellTexRow(y), *tb = cur.cellTexRow(y + s);
      for (int k = 0; k < B; ++k) {
        if (t0 + size_t(k) >= c.moving.size() || c.moving[t0 + size_t(k)] != 1) continue;
        if (t1 + size_t(k) >= c.moving.size() || c.moving[t1 + size_t(k)] != 1) continue;
        for (int col = cur.bandLo[size_t(k)]; col < cur.bandLo[size_t(k) + 1]; ++col) {
          if (!(ta[col] | tb[col])) continue;
          // Ignore vertically constant edges (card borders, vertical rules):
          // genuine vertical periodicity varies between y and y + s.
          if (absDiff(ca[col], cm2[col]) <= tol && absDiff(ca[col], cm3[col]) <= tol) continue;
          ++inf;
          agree += absDiff(ca[col], cb[col]) <= tol;
        }
      }
    }
    if (inf >= unsigned(4 * opts_.minEvidenceRows) && double(agree) / inf >= 0.90) return true;
  }
  return false;
}

namespace {
// A frame whose cells agree less than this with the frame some rows further down
// is no list of alike rows. A panel beside the list may be nearly half of it.
constexpr double kRowsAlike = .4;
// Four lines near `y` that a list of rows `step` apart has copies of it on: two an
// odd number of rows away and two an even number, as rows come in two shades.
struct RowCopies {
  int row[4] = {}, n = 0;
  RowCopies(int h, int y, int step) {
    for (int odd : {1, 0}) {
      const int full = n + 2;
      for (int k = 2 - odd; k <= 4; k += 2)
        for (int z : {y - k * step, y + k * step})
          if (z >= 0 && z < h && n < full) row[n++] = z;
    }
  }
};
}  // namespace

// How far down the next copy of a row is, in a list whose rows look alike: the
// shortest step at which the frame is as much like itself as at any other, or
// nearly. 0 when there is none within a third of the frame, or the frame is no
// such list.
int ScrollTracker::rowStep(const Signature& sig, const uint16_t* closed) const {
  // Asked more than once about a frame.
  const size_t blocks = size_t(blockRowCount_) * size_t(sig.cells);
  if (rowStepOf_ != &sig || !std::equal(closed, closed + blocks, rowStepClosed_.begin(), rowStepClosed_.end())) {
    rowStep_ = findRowStep(sig, closed);
    rowStepClosed_.assign(closed, closed + blocks);
    rowStepOf_ = &sig;
  }
  return rowStep_;
}

int ScrollTracker::findRowStep(const Signature& sig, const uint16_t* closed) const {
  const int H = sig.h, C = sig.cells;
  const auto block = [&](int y) { return size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C); };
  std::vector<uint16_t> open(size_t(blockRowCount_) * size_t(C));
  std::transform(closed, closed + open.size(), open.begin(), [](uint16_t c) { return uint16_t(c ? 0 : 1); });
  // How much of the frame looks like the frame `s` lines on: in all lines, or in
  // the best two thirds of them.
  struct Line {
    unsigned agree, inf;
  };
  std::vector<Line> lines;
  const auto alike = [&](int s, bool best) {
    lines.clear();
    unsigned all = 0, agree = 0, inf = 0;
    for (int y : anchors_) {
      if (y + s >= H) continue;
      Line l{0, 0};
      lanes(sig.cellRow(y) + cellLo_, sig.cellRow(y + s) + cellLo_, sig.cellTexRow(y) + cellLo_,
            sig.cellTexRow(y + s) + cellLo_, &open[block(y) + size_t(cellLo_)], &open[block(y + s) + size_t(cellLo_)],
            cellHi_ - cellLo_, unsigned(opts_.cellTolerance), l.agree, l.inf);
      if (!l.inf) continue;
      lines.push_back(l);
      all += l.inf;
    }
    if (best)
      std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.agree * b.inf > b.agree * a.inf; });
    for (const Line& l : lines) {
      if (best && 3 * inf >= 2 * all) break;
      agree += l.agree;
      inf += l.inf;
    }
    return inf >= unsigned(2 * opts_.minEvidenceRows) ? double(agree) / inf : 0.0;
  };
  std::vector<double> like(size_t(H / 3 + 2), 0.0);
  for (int s = kSamePlaceRows; 3 * s <= H; ++s) like[size_t(s)] = alike(s, false);
  const double most = *std::max_element(like.begin(), like.end());
  if (most < kRowsAlike) return 0;
  int step = kSamePlaceRows;
  while (3 * step <= H && !(like[size_t(step)] >= most - kRepeatMargin && like[size_t(step)] >= like[size_t(step) + 1])) ++step;
  if (3 * step > H) return 0;
  // In a short list the lit row is in many of the pairs, but in fewer of them at a
  // step of some rows too many. In its best lines the list then fits nearly as well
  // at the right one, which a wrong one is far from.
  const double enough = std::max(kRowsAlike, alike(step, true) - 3 * kRepeatMargin);
  for (int rows = 6; rows > 1; --rows)
    if (step % rows == 0 && step / rows >= kSamePlaceRows && alike(step / rows, true) >= enough) return step / rows;
  return step;
}

bool ScrollTracker::sameCell(const Signature& a, int y, const Signature& b, int z, int c) const {
  return absDiff(a.cellRow(y)[c], b.cellRow(z)[c]) <= unsigned(opts_.cellTolerance) &&
         ((a.cellTexRow(y)[c] | b.cellTexRow(z)[c]) || plainSameColour(a.sampleRow(y)[c], b.sampleRow(z)[c]));
}

// What stands in front of a list or beside it says nothing about whether the list
// moved, and it kept a list that repeats from looking like one (#3588). Both of
// these close its cells for that check.
//
// A row stands in front where most of its cells differ from copies of the row that
// are like each other: the lit row under the pointer.
void ScrollTracker::closeRowInFront(const Signature& sig, std::vector<uint16_t>& closed, int step) const {
  const int H = sig.h, C = sig.cells;
  // The first and the last line of a block say whether such a row reaches into it,
  // and 64 cells or a few more whether most of the line is different.
  const int every = std::max(1, (cellHi_ - cellLo_) / 64);
  for (int r = 0; r < blockRowCount_; ++r) {
    uint16_t* pin = &closed[size_t(r) * size_t(C)];
    bool front = false;
    for (int y : {r * opts_.blockRows, std::min((r + 1) * opts_.blockRows, H) - 1}) {
      if (front) break;
      const RowCopies copies(H, y, step);
      int lit = 0, open = 0, all = 0;
      // Until those left can't make it most of them.
      for (int c = cellLo_; c < cellHi_ && 2 * lit + (cellHi_ - c - 1) / every + 1 > open; c += every) {
        ++all;
        if (pin[c]) continue;
        ++open;
        // How many look like this line, and like each copy, themselves included.
        int own = 1, alike[4] = {1, 1, 1, 1};
        for (int i = 0; i < copies.n; ++i) own += sameCell(sig, y, sig, copies.row[i], c);
        if (own >= copies.n) continue;
        for (int i = 0; i < copies.n; ++i) {
          for (int k = 0; k < i; ++k)
            if (sameCell(sig, copies.row[k], sig, copies.row[i], c)) ++alike[k], ++alike[i];
        }
        lit += *std::max_element(alike, alike + 4) > own;
      }
      front |= 2 * lit > open && 4 * open >= all;
    }
    if (front) std::fill_n(pin, C, uint16_t(1));
  }
}

// A place found with a row left out has to fit in all that is left, but for a caret,
// and no other may fit nearly as well.
constexpr double kFitsAll = .998, kFitsNearlyAll = .995;

// Leaves the lit row under the pointer out of the comparison of two frames: where it
// is now and where it was. Those rows disagree at the step a list moved by, while a
// step too many leaves them out of the overlap and fits better (#3650). False unless
// one row stands in front in each frame, and one pointer can be on both: a row that
// moves with the page belongs to it.
bool ScrollTracker::leaveOutRowInFront(const Signature& cur, const Signature& ref) {
  const int C = cur.cells;
  const int step = rowStep(cur, closed16_.data());
  if (!step) return false;
  int first[2] = {-1, -1}, last[2] = {-1, -1};
  std::vector<uint8_t> front[2];
  for (int k : {0, 1}) {
    std::vector<uint16_t> closed = closed16_;
    for (size_t i = 0; k && i < closed.size(); ++i) closed[i] = uint16_t(closed[i] | exclRef_[i]);
    const std::vector<uint16_t> before = closed;
    closeRowInFront(k ? ref : cur, closed, step);
    front[k].assign(size_t(blockRowCount_), 0);
    for (int r = 0; r < blockRowCount_; ++r) {
      const size_t at = size_t(r) * size_t(C);
      if (std::equal(&before[at], &before[at] + C, &closed[at])) continue;
      front[k][size_t(r)] = 1;
      if (first[k] < 0) first[k] = r;
      last[k] = r;
    }
    if (first[k] < 0 || (last[k] - first[k] - 1) * opts_.blockRows >= step) return false;
  }
  if (first[0] > last[1] || first[1] > last[0]) return false;
  front_[0] = std::move(front[0]);
  front_[1] = std::move(front[1]);
  leaveOutFront(cur, ref);
  return true;
}

void ScrollTracker::leaveOutFront(const Signature& cur, const Signature& ref) {
  const int B = cur.bands, C = cur.cells;
  for (int y = 0; y < cur.h; ++y) {
    if (inFront(cur, y)) {
      std::fill_n(&bandIncl_[size_t(y) * B], B, uint16_t(0));
      std::fill_n(&cellIncl_[size_t(y) * C], C, uint16_t(0));
    }
    if (inFront(ref, y)) {
      std::fill_n(&refBandIncl_[size_t(y) * B], B, uint16_t(0));
      std::fill_n(&refCellIncl_[size_t(y) * C], C, uint16_t(0));
    }
  }
}

// A cell stands beside the list, as in a side panel, where nothing changed since
// `other` and nothing repeats. Such cells may not be most of the frame.
void ScrollTracker::closeBesideList(const Signature& sig, const Signature& other, std::vector<uint16_t>& closed,
                                    int step) const {
  const int H = sig.h, C = sig.cells;
  const auto block = [&](int y) { return size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C); };
  const size_t lo = size_t(cellLo_), hi = size_t(cellHi_);
  std::vector<uint16_t> still(closed.size(), 1), alone(closed.size(), 0), same(size_t(C), 0), repeats = same;
  const auto compare = [&](int y, const Signature& in, int z) {
    sameLanes(sig.cellRow(y) + lo, in.cellRow(z) + lo, sig.cellTexRow(y) + lo, in.cellTexRow(z) + lo, sig.sampleRow(y) + lo,
              in.sampleRow(z) + lo, int(hi - lo), unsigned(opts_.cellTolerance), same.data() + lo);
  };
  for (int y = 0; y < H; ++y) {
    uint16_t *stands = &still[block(y)], *single = &alone[block(y)];
    if (std::none_of(stands + lo, stands + hi, [](uint16_t v) { return v != 0; })) continue;
    compare(y, other, y);
    for (size_t c = lo; c < hi; ++c) stands[c] &= same[c];
    const RowCopies copies(H, y, step);
    std::fill(repeats.begin(), repeats.end(), uint16_t(0));
    for (int i = 0; i < copies.n; ++i) {
      compare(y, sig, copies.row[i]);
      for (size_t c = lo; c < hi; ++c) repeats[c] |= same[c];
    }
    for (size_t c = lo; c < hi; ++c) single[c] = uint16_t(single[c] | (repeats[c] ^ 1));
  }
  unsigned left = 0, asked = 0;
  for (int y = 0; y < H; ++y)
    for (int c = cellLo_; c < cellHi_; ++c) {
      const size_t at = block(y) + size_t(c);
      if (!closed[at] && sig.cellTexRow(y)[c]) ++(alone[at] && still[at] ? left : asked);
    }
  if (left > asked) return;
  for (size_t i = 0; i < closed.size(); ++i)
    if (alone[i] && still[i]) closed[i] = 1;
}

// Whether what changed since `ref` is what a list looks like that moved by whole
// rows: in those cells `cur` shows what `ref` has some rows further up or down.
// A video, or a table whose numbers change, doesn't.
bool ScrollTracker::movedByRows(const Signature& cur, const Signature& ref, const std::vector<uint16_t>& curClosed,
                                const std::vector<uint16_t>& refClosed, int step) const {
  const int H = cur.h, C = cur.cells;
  const auto pins = [&](const std::vector<uint16_t>& closed, int y) {
    return &closed[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
  };
  const auto alike = [&](int y, int z, int c) {
    return absDiff(cur.cellRow(y)[c], ref.cellRow(z)[c]) <= unsigned(opts_.cellTolerance);
  };
  std::vector<std::pair<int, int>> changed;
  for (int y = 0; y < H; ++y) {
    const uint16_t *pin = pins(curClosed, y), *was = pins(refClosed, y);
    for (int c = cellLo_; c < cellHi_; ++c)
      if (!pin[c] && !was[c] && (cur.cellTexRow(y)[c] | ref.cellTexRow(y)[c]) && !alike(y, y, c)) changed.emplace_back(y, c);
  }
  // A few thousand of them are enough. A third of them has to be on screen in both.
  const size_t every = std::max<size_t>(1, changed.size() / 4096), all = (changed.size() + every - 1) / every;
  for (int d = step; d < H; d += step)
    for (int shift : {d, -d}) {
      size_t on = 0, fit = 0;
      for (size_t i = 0; i < changed.size(); i += every) {
        const auto [y, c] = changed[i];
        if (y + shift < 0 || y + shift >= H || pins(refClosed, y + shift)[c]) continue;
        ++on;
        fit += alike(y, y + shift, c);
      }
      if (3 * on >= all && on >= size_t(opts_.minEvidenceRows) && 10 * fit >= 8 * on) return true;
    }
  return false;
}

// True when the frame has repeating rows (rowStep > 0) and `c`'s moving
// overlap lacks enough agreeing distinctive (non-repeating) cells to prove
// the offset (#3510). Repeating boilerplate that agrees proves nothing;
// repeating cells that genuinely disagree (not a <=1 px vertical blend such as
// subpixel-rounded icons, e.g. a tens digit on a 10-row shift) still count
// against the placement.
bool ScrollTracker::lacksDistinctiveRows(const Signature& cur, const Signature& ref, const Candidate& c) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  if (std::abs(c.d) < kSamePlaceRows || std::abs(c.d) >= H) return false;
  // Fast band-level prefilter so non-repeating pages never pay findRowStep().
  bool maybeList = (rowStepOf_ == &cur && rowStep_ > 0);
  if (!maybeList) {
    std::vector<uint16_t> open(size_t(blockRowCount_) * size_t(B));
    for (size_t i = 0; i < open.size(); ++i) open[i] = uint16_t(bandPinned16_[i] ? 0 : 1);
    const unsigned btol = unsigned(bandTol_);
    for (int s = kSamePlaceRows; 3 * s <= H && !maybeList; ++s) {
      unsigned ag = 0, inf = 0;
      for (size_t ai = 0; ai < anchors_.size(); ai += 2) {
        const int y = anchors_[ai];
        if (y + s >= H) continue;
        const size_t ba = size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(B);
        const size_t bb = size_t(std::min((y + s) / opts_.blockRows, blockRowCount_ - 1)) * size_t(B);
        lanes(cur.bandRow(y), cur.bandRow(y + s), cur.bandTexRow(y), cur.bandTexRow(y + s), &open[ba], &open[bb], B,
              btol, ag, inf);
      }
      if (inf >= unsigned(opts_.minEvidenceRows) && double(ag) >= kRowsAlike * double(inf)) maybeList = true;
    }
  }
  if (!maybeList) return false;
  const int step = rowStep(cur, closed16_.data());
  if (step <= 0) return false;
  const int y0 = std::max(0, -c.d), y1 = std::min(H, H - c.d);
  const unsigned tol = unsigned(opts_.cellTolerance);
  const auto block = [&](int y) { return size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C); };
  const auto refBlocked = [&](int y, int col) {
    const size_t at = block(y) + size_t(col);
    return (closed_[at] | ghost_[at] | exclRef_[at]) != 0;
  };
  const auto repeatsIn = [&](const Signature& sig, int yy, int col, int band, long long sigPos, bool isRef) {
    int chk = 0, mat = 0;
    for (int m : {1, 2})
      for (int zz : {yy - m * step, yy + m * step}) {
        if (zz < 0 || zz >= H) continue;
        if (isRef ? refBlocked(zz, col) : (closed16_[block(zz) + size_t(col)] != 0)) continue;
        if (hasDyn_ && store_->has(sigPos + zz) && store_->dynRow(sigPos + zz)[band]) continue;
        ++chk;
        mat += absDiff(sig.cellRow(yy)[col], sig.cellRow(zz)[col]) <= tol;
      }
    return chk > 0 && mat * 2 >= chk;
  };
  const auto between = [&](unsigned v, unsigned a, unsigned b) {
    return v + tol >= std::min(a, b) && v <= std::max(a, b) + tol;
  };
  unsigned distAg = 0, distInf = 0;
  for (int y = y0; y < y1; y += 2) {
    const int yr = y + c.d;
    const size_t tr = size_t(y / kTileRows) * size_t(B);
    const uint16_t* pc = &closed16_[block(y)];
    const uint16_t* ic = &cellIncl_[size_t(y) * size_t(C)];
    const uint16_t* ir = &refCellIncl_[size_t(yr) * size_t(C)];
    for (int k = 0; k < B; ++k) {
      if (tr + size_t(k) >= c.moving.size() || c.moving[tr + size_t(k)] != 1) continue;
      for (int col = cur.bandLo[size_t(k)]; col < cur.bandLo[size_t(k) + 1]; ++col) {
        if (pc[col] || refBlocked(yr, col) || !ic[col] || !ir[col]) continue;
        if (!(cur.cellTexRow(y)[col] | ref.cellTexRow(yr)[col])) continue;
        const unsigned vCur = cur.cellRow(y)[col], vRef = ref.cellRow(yr)[col];
        const bool ag = absDiff(vCur, vRef) <= tol;
        if (repeatsIn(cur, y, col, k, lastPos_ + c.d, false) && repeatsIn(ref, yr, col, k, lastPos_, true)) {
          if (ag) continue;
          const bool subpixel =
              (yr > 0 && between(vCur, vRef, ref.cellRow(yr - 1)[col])) ||
              (yr + 1 < H && between(vCur, vRef, ref.cellRow(yr + 1)[col])) ||
              (y > 0 && between(vRef, vCur, cur.cellRow(y - 1)[col])) ||
              (y + 1 < H && between(vRef, vCur, cur.cellRow(y + 1)[col]));
          if (subpixel) continue;
        }
        ++distInf;
        distAg += ag;
      }
    }
  }
  return distAg < 4u || distAg * 4u < distInf * 3u;
}

// True when the entire overlap of `d` repeats verbatim elsewhere inside `cur`
// or `ref` at an agreement matching the pair's own overlap: via a full-slice
// shift within one frame, full-coverage internal periodicity (period <=
// overlap / 2), or (when `peerOffsets` supplies a strictly larger-overlap
// accepted same-column peer and pair agreement is >= 0.998) a joint-frame
// shifted pair whose per-row frame rescues lie within one stationary screen
// band of at most min(112, H / 4) px apart and <= 16 px gap between cur- and
// ref-rescued ranges (capped at 64 full evaluations). Distinguishes a
// period-shifted repeating-table match (such as 80- or 240-row repeating rows)
// from a match anchored by unique content (such as section headers or numbered
// rows) without preferring smaller offsets (#2703).
bool ScrollTracker::overlapRepeats(const Signature& cur, const Signature& ref, int d, double* shareOut,
                                   const std::vector<int>* peerOffsets) const {
  if (shareOut) *shareOut = 0.0;
  const int H = cur.h, B = cur.bands, C = cur.cells;
  const unsigned tol = unsigned(opts_.cellTolerance);
  int y0 = std::max(0, -d), y1 = std::min(H, H - d);
  const unsigned btol = unsigned(bandTol_);
  const int minTexRows = std::max(1, opts_.minEvidenceRows / 2);
  const unsigned minInf = unsigned(2 * opts_.minEvidenceRows);

  // Preserve the reference frame's exclusion snapshot (exclRef_) when the
  // excluded rectangle moved between ref and cur.
  std::vector<uint16_t> curClosedBuf, curBandBuf, refClosedBuf, refBandBuf;
  const uint16_t* curCellMask = closed16_.data();
  const uint16_t* refCellMask = curCellMask;
  const uint16_t* curBandMask = bandPinned16_.data();
  const uint16_t* refBandMask = curBandMask;
  const auto closedBands = [&](const std::vector<uint16_t>& cells) {
    std::vector<uint16_t> bands(size_t(blockRowCount_) * size_t(B), 0);
    for (int r = 0; r < blockRowCount_; ++r)
      for (int k = 0; k < B; ++k)
        for (int c = bandLo_[size_t(k)]; c < bandLo_[size_t(k) + 1]; ++c)
          if (cells[size_t(r) * size_t(C) + size_t(c)]) {
            bands[size_t(r) * size_t(B) + size_t(k)] = 1;
            break;
          }
    return bands;
  };
  if (exclRef_ != excl_) {
    refClosedBuf.assign(closed_.begin(), closed_.end());
    for (size_t i = 0; i < refClosedBuf.size() && i < exclRef_.size(); ++i)
      refClosedBuf[i] = uint16_t(refClosedBuf[i] | exclRef_[i]);
    for (size_t i = 0; i < refClosedBuf.size() && i < ghost_.size(); ++i)
      refClosedBuf[i] = uint16_t(refClosedBuf[i] | ghost_[i]);
    refBandBuf = closedBands(refClosedBuf);
    refCellMask = refClosedBuf.data();
    refBandMask = refBandBuf.data();
  }

  if (d == 0) {
    // At rest a heading not known yet fits as well as the rows under it. Only
    // the rows between the first and the last that changed are asked.
    const auto changed = [&](int y) {
      const size_t at = size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C);
      const uint8_t* dyn = hasDyn_ && store_->has(lastPos_ + y) ? store_->dynRow(lastPos_ + y) : nullptr;
      for (int k = 0; k < B; ++k)
        for (int c = std::max(cellLo_, bandLo_[size_t(k)]); c < std::min(cellHi_, bandLo_[size_t(k) + 1]); ++c)
          if (!(dyn && dyn[k]) && !curCellMask[at + size_t(c)] && !refCellMask[at + size_t(c)] &&
              absDiff(cur.cellRow(y)[c], ref.cellRow(y)[c]) > tol)
            return true;
      return false;
    };
    while (y0 < y1 && !changed(y0)) ++y0;
    while (y0 < y1 && !changed(y1 - 1)) --y1;
    if (y1 - y0 < opts_.minOverlapRows) return false;
    if (const int step = rowStep(cur, curCellMask)) {
      const size_t cells = size_t(blockRowCount_) * size_t(C);
      curClosedBuf.assign(curCellMask, curCellMask + cells);
      refClosedBuf = std::vector<uint16_t>(refCellMask, refCellMask + cells);
      closeRowInFront(cur, curClosedBuf, step);
      closeRowInFront(ref, refClosedBuf, step);
      // Once the page has moved, a panel beside the list that is still the same
      // doesn't show that it came back.
      if (skipsSincePlaced_ > 0 || movedByRows(cur, ref, curClosedBuf, refClosedBuf, step)) {
        closeBesideList(cur, ref, curClosedBuf, step);
        closeBesideList(ref, cur, refClosedBuf, step);
      }
      curBandBuf = closedBands(curClosedBuf);
      refBandBuf = closedBands(refClosedBuf);
      curCellMask = curClosedBuf.data();
      refCellMask = refClosedBuf.data();
      curBandMask = curBandBuf.data();
      refBandMask = refBandBuf.data();
    }
  }
  if (d != 0 && !front_[0].empty()) {
    const size_t cells = size_t(blockRowCount_) * size_t(C);
    curClosedBuf.assign(curCellMask, curCellMask + cells);
    refClosedBuf = std::vector<uint16_t>(refCellMask, refCellMask + cells);
    for (int r = 0; r < blockRowCount_; ++r) {
      if (front_[0][size_t(r)]) std::fill_n(&curClosedBuf[size_t(r) * size_t(C)], C, uint16_t(1));
      if (front_[1][size_t(r)]) std::fill_n(&refClosedBuf[size_t(r) * size_t(C)], C, uint16_t(1));
    }
    curBandBuf = closedBands(curClosedBuf);
    refBandBuf = closedBands(refClosedBuf);
    curCellMask = curClosedBuf.data();
    refCellMask = refClosedBuf.data();
    curBandMask = curBandBuf.data();
    refBandMask = refBandBuf.data();
  }
  const int L = y1 - y0;
  if (L < opts_.minOverlapRows) return false;

  // Exact cell + plain-colour comparison on every second row (matching cellTally
  // and selfRepeat). When minRepAbort > 0, visits stride-16 rows first and aborts
  // as soon as remaining unmasked cells cannot reach minRepAbort.
  const unsigned activeCells = unsigned(cellHi_ - cellLo_);
#if defined(__SSE2__)
  const __m128i vZero = _mm_setzero_si128();
  const __m128i vOne = _mm_set1_epi16(1);
  const __m128i vTol = _mm_set1_epi16(short(tol));
  const __m128i vColTol = _mm_set1_epi8(char(kPlainColourTol));
#endif
  const auto compareRows = [&](const Signature& sa, int a0, long long posA, const uint16_t* maskA, const Signature& sb,
                               int b0, long long posB, const uint16_t* maskB, int rows, double minRepAbort,
                               const uint16_t* rowTex, unsigned remTex, int* texRowsOut, unsigned* infOut) -> double {
    unsigned agree = 0, disagree = 0, inf = 0;
    int texRows = 0;
    int remRows = (rows + 1) / 2;
    const auto visitRow = [&](int i) {
      const int ya = a0 + i, yb = b0 + i;
      const uint16_t* pa = &maskA[size_t(std::min(ya / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
      const uint16_t* pb = &maskB[size_t(std::min(yb / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
      const uint16_t *va = sa.cellRow(ya), *vb = sb.cellRow(yb);
      const uint16_t *ta = sa.cellTexRow(ya), *tb = sb.cellTexRow(yb);
      const uint32_t *ca = sa.sampleRow(ya), *cb = sb.sampleRow(yb);
      unsigned rowTexAgree = 0;
      const auto compareSpan = [&](int lo, int hi) {
        int c = lo;
#if defined(__SSE2__)
        __m128i okSum = vZero, badSum = vZero;
        for (; c + 8 <= hi; c += 8) {
          const __m128i unmasked = _mm_cmpeq_epi16(_mm_or_si128(ld(pa + c), ld(pb + c)), vZero);
          const __m128i tex = _mm_cmpeq_epi16(_mm_or_si128(ld(ta + c), ld(tb + c)), vOne);
          const __m128i valSame = le(absd(ld(va + c), ld(vb + c)), vTol);
          const __m128i ca0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ca + c));
          const __m128i cb0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cb + c));
          const __m128i cd0 = _mm_or_si128(_mm_subs_epu8(ca0, cb0), _mm_subs_epu8(cb0, ca0));
          const __m128i cs0 = _mm_cmpeq_epi32(_mm_subs_epu8(cd0, vColTol), vZero);
          const __m128i ca1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ca + c + 4));
          const __m128i cb1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cb + c + 4));
          const __m128i cd1 = _mm_or_si128(_mm_subs_epu8(ca1, cb1), _mm_subs_epu8(cb1, ca1));
          const __m128i cs1 = _mm_cmpeq_epi32(_mm_subs_epu8(cd1, vColTol), vZero);
          const __m128i colSame = _mm_packs_epi32(cs0, cs1);
          const __m128i same = _mm_and_si128(valSame, _mm_or_si128(tex, colSame));
          // Agreeing informative cells are unmasked && tex && same; disagreeing are unmasked && !same.
          const __m128i ok = _mm_and_si128(_mm_and_si128(unmasked, tex), same);
          const __m128i bad = _mm_andnot_si128(same, unmasked);
          okSum = _mm_sub_epi16(okSum, ok);
          badSum = _mm_sub_epi16(badSum, bad);
        }
        const unsigned okN = hsum(okSum), badN = hsum(badSum);
        agree += okN;
        disagree += badN;
        inf += okN + badN;
        rowTexAgree += okN;
#endif
        for (; c < hi; ++c) {
          if (pa[c] || pb[c]) continue;
          const bool tex = (ta[c] | tb[c]) != 0;
          if (!tex && va[c] == vb[c] && ca[c] == cb[c]) continue;
          const bool same = absDiff(va[c], vb[c]) <= tol && (tex || plainSameColour(ca[c], cb[c]));
          if (!tex && same) continue;
          ++inf;
          agree += same;
          disagree += !same;
          rowTexAgree += tex && same;
        }
      };
      if (!hasDyn_) {
        compareSpan(cellLo_, cellHi_);
      } else {
        const uint8_t* da = store_->has(posA + ya) ? store_->dynRow(posA + ya) : nullptr;
        const uint8_t* db = store_->has(posB + yb) ? store_->dynRow(posB + yb) : nullptr;
        for (int k = 0; k < B; ++k) {
          if ((da && da[k]) || (db && db[k])) continue;
          compareSpan(sa.bandLo[size_t(k)], sa.bandLo[size_t(k) + 1]);
        }
      }
      texRows += rowTexAgree >= 2;
      --remRows;
      if (rowTex) remTex -= unsigned(rowTex[ya]) + unsigned(rowTex[yb]);
    };

    if (minRepAbort > 0.0 && rowTex) {
      for (int i = 0; i < rows; i += 16) {
        visitRow(i);
        const unsigned maxAgree = agree + std::min(remTex, unsigned(remRows) * activeCells);
        if (double(maxAgree) < minRepAbort * double(maxAgree + disagree)) return 0.0;
      }
      for (int i = 0; i < rows; i += 2) {
        if ((i & 15) == 0) continue;
        visitRow(i);
        const unsigned maxAgree = agree + std::min(remTex, unsigned(remRows) * activeCells);
        if (double(maxAgree) < minRepAbort * double(maxAgree + disagree)) return 0.0;
      }
    } else {
      for (int i = 0; i < rows; i += 2) visitRow(i);
    }
    if (texRowsOut) *texRowsOut = texRows;
    if (infOut) *infOut = inf;
    return inf ? double(agree) / double(inf) : 0.0;
  };

  if (shareOut) {
    *shareOut = compareRows(cur, y0, lastPos_ + d, curCellMask, ref, y0 + d, lastPos_, refCellMask, L, 0.0, nullptr, 0,
                            nullptr, nullptr);
    return false;
  }
  bool pairReady = false, pairValid = false;
  double minRep = kWholeShare, pairShareVal = 0.0;
  const auto ensurePair = [&]() {
    if (pairReady) return pairValid;
    pairReady = true;
    unsigned pairInf = 0;
    int pairTexRows = 0;
    pairShareVal = compareRows(cur, y0, lastPos_ + d, curCellMask, ref, y0 + d, lastPos_, refCellMask, L,
                               0.0, nullptr, 0, &pairTexRows, &pairInf);
    if (pairTexRows < minTexRows || pairInf < minInf) return false;
    const double pairErr = 1.0 - pairShareVal;
    const double maxErr = pairErr + std::min(opts_.tieCells, std::max(0.002, pairErr));
    minRep = std::max(kWholeShare, 1.0 - maxErr);
    pairValid = true;
    return true;
  };

  const auto sliceRepeats = [&](const Signature& sig, int a0, int a1, long long sigPos, const uint16_t* cellMask,
                                const uint16_t* bandMask) {
    const int len = a1 - a0;
    std::vector<int> rich;
    rich.reserve(size_t(len));
    for (int y = a0; y < a1; ++y) {
      const uint16_t* pin = &bandMask[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
      if (countAndNot(sig.bandTexRow(y), pin, B) >= 1) rich.push_back(y);
    }
    if (rich.empty()) return false;
    std::vector<int> probes;
    const size_t n = rich.size();
    const size_t probeCount = std::min<size_t>(n, 24);
    probes.reserve(probeCount);
    const size_t step = std::max<size_t>(1, size_t(double(n) * 0.6180339887));
    size_t at = 0;
    std::vector<uint8_t> used(n, 0);
    for (size_t i = 0; i < probeCount; ++i) {
      while (used[at]) at = (at + 1) % n;
      used[at] = 1;
      probes.push_back(rich[at]);
      at = (at + step) % n;
    }

    const auto bandPrefilter = [&](int from, int count, int shift) {
      unsigned agree = 0, inf = 0;
      int seen = 0;
      for (int y : probes) {
        if (y < from || y >= from + count) continue;
        const int z = y + shift;
        const uint16_t* pa = &bandMask[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
        const uint16_t* pb = &bandMask[size_t(std::min(z / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
        const uint8_t* da = hasDyn_ && store_->has(sigPos + y) ? store_->dynRow(sigPos + y) : nullptr;
        const uint8_t* db = hasDyn_ && store_->has(sigPos + z) ? store_->dynRow(sigPos + z) : nullptr;
        const uint16_t *va = sig.bandRow(y), *vb = sig.bandRow(z);
        const uint16_t *ta = sig.bandTexRow(y), *tb = sig.bandTexRow(z);
        for (int k = 0; k < B; ++k) {
          if (pa[k] || pb[k] || (da && da[k]) || (db && db[k]) || !(ta[k] | tb[k])) continue;
          ++inf;
          agree += absDiff(va[k], vb[k]) <= btol;
        }
        ++seen;
        if ((seen == 4 || seen == 12) && inf >= 16 && double(agree) / double(inf) < 0.75) return false;
      }
      return inf == 0 || double(agree) / double(inf) >= 0.80;
    };

    // Lazily precompute per-row unmasked textured cell counts and parity prefix
    // sums only if at least one shift passes bandPrefilter.
    std::vector<uint16_t> rowTex;
    std::array<std::vector<unsigned>, 2> prefTex;
    const auto ensureTexPrefix = [&]() {
      if (!rowTex.empty()) return;
      rowTex.assign(size_t(H), 0);
      prefTex[0].assign(size_t(H) + 1, 0);
      prefTex[1].assign(size_t(H) + 1, 0);
      for (int y = 0; y < H; ++y) {
        const uint16_t* pm = &cellMask[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
        const unsigned cnt = countAndNot(sig.cellTexRow(y) + cellLo_, pm + cellLo_, cellHi_ - cellLo_);
        rowTex[size_t(y)] = uint16_t(cnt);
        prefTex[0][size_t(y) + 1] = prefTex[0][size_t(y)] + ((y & 1) == 0 ? cnt : 0u);
        prefTex[1][size_t(y) + 1] = prefTex[1][size_t(y)] + ((y & 1) == 1 ? cnt : 0u);
      }
    };
    const auto paritySum = [&](int start, int rows) {
      const int par = start & 1;
      return prefTex[size_t(par)][size_t(start + rows)] - prefTex[size_t(par)][size_t(start)];
    };

    // 1. Full-slice repetition: the entire [a0, a1) matches [a0 + s, a1 + s) inside sig.
    for (int s = -a0; s <= H - a1; ++s) {
      if (std::abs(s) < kSamePlaceRows) continue;
      if (!bandPrefilter(a0, len, s)) continue;
      if (!ensurePair()) return false;
      ensureTexPrefix();
      int texRows = 0;
      unsigned inf = 0;
      const unsigned rem = paritySum(a0, len) + paritySum(a0 + s, len);
      const double rep = compareRows(sig, a0, sigPos, cellMask, sig, a0 + s, sigPos, cellMask, len, minRep,
                                     rowTex.data(), rem, &texRows, &inf);
      if (texRows >= minTexRows && inf >= minInf && rep >= minRep) return true;
    }

    // 2. Full-coverage internal periodicity: period p <= len / 2 so every row in
    //    [a0, a1) participates in [a0, a1 - p) vs [a0 + p, a1) with no gap.
    for (int p = kSamePlaceRows; 2 * p <= len; ++p) {
      const int rows = len - p;
      if (!bandPrefilter(a0, rows, p)) continue;
      if (!ensurePair()) return false;
      ensureTexPrefix();
      int texRows = 0;
      unsigned inf = 0;
      const unsigned rem = paritySum(a0, rows) + paritySum(a0 + p, rows);
      const double rep = compareRows(sig, a0, sigPos, cellMask, sig, a0 + p, sigPos, cellMask, rows, minRep,
                                     rowTex.data(), rem, &texRows, &inf);
      if (texRows >= minTexRows && inf >= minInf && rep >= minRep) return true;
    }
    return false;
  };

  if (sliceRepeats(cur, y0, y1, lastPos_ + d, curCellMask, curBandMask) ||
      sliceRepeats(ref, y0 + d, y1 + d, lastPos_, refCellMask, refBandMask))
    return true;
  if (!peerOffsets || peerOffsets->empty()) return false;
  const bool hasLargerPeer = std::any_of(peerOffsets->begin(), peerOffsets->end(), [&](int dp) {
    return dp != 0 && dp != d && std::abs(dp) < std::abs(d);
  });
  if (!hasLargerPeer || !ensurePair() || pairShareVal < 0.998) return false;

  // Joint-frame repeat check under a local screen-anchored disturbance (e.g. a
  // stationary hover row highlight, #2703): when cur and ref also align at a
  // strictly larger-overlap accepted same-column offset `dPeer`, a repeating
  // copy of this near-exact overlap lies at qCur in cur and qRef = qCur + dPeer
  // in ref. A stationary highlight on distinct page rows obscures different
  // rows in cur vs ref, so selecting the higher-agreement unmasked frame per
  // row (never mixing cells across frames within a row) proves the entire
  // L-row overlap repeats verbatim while still rejecting unique content absent
  // from both frames at (qCur, qRef).
  const double jointMinRep = std::max(minRep, 0.998);
  const int r0 = y0 + d;
  std::vector<int> richOff;
  richOff.reserve(size_t(L));
  for (int i = 0; i < L; ++i) {
    const int yc = y0 + i, yr = r0 + i;
    const uint16_t* pc = &curBandMask[size_t(std::min(yc / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
    const uint16_t* pr = &refBandMask[size_t(std::min(yr / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
    if (countAndNot(cur.bandTexRow(yc), pc, B) >= 1 || countAndNot(ref.bandTexRow(yr), pr, B) >= 1) richOff.push_back(i);
  }
  if (richOff.empty()) return false;
  std::vector<int> probes;
  const size_t nRich = richOff.size();
  const size_t probeCount = std::min<size_t>(nRich, 24);
  probes.reserve(probeCount);
  const size_t step = std::max<size_t>(1, size_t(double(nRich) * 0.6180339887));
  size_t at = 0;
  std::vector<uint8_t> used(nRich, 0);
  for (size_t i = 0; i < probeCount; ++i) {
    while (used[at]) at = (at + 1) % nRich;
    used[at] = 1;
    probes.push_back(richOff[at]);
    at = (at + step) % nRich;
  }

  const auto bandRowMatch = [&](const Signature& sig, int ya, int yb, long long sigPos, const uint16_t* bandMask) {
    const uint16_t* pa = &bandMask[size_t(std::min(ya / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
    const uint16_t* pb = &bandMask[size_t(std::min(yb / opts_.blockRows, blockRowCount_ - 1)) * size_t(B)];
    const uint8_t* da = hasDyn_ && store_->has(sigPos + ya) ? store_->dynRow(sigPos + ya) : nullptr;
    const uint8_t* db = hasDyn_ && store_->has(sigPos + yb) ? store_->dynRow(sigPos + yb) : nullptr;
    const uint16_t *va = sig.bandRow(ya), *vb = sig.bandRow(yb);
    const uint16_t *ta = sig.bandTexRow(ya), *tb = sig.bandTexRow(yb);
    unsigned agree = 0, inf = 0;
    for (int k = 0; k < B; ++k) {
      if (pa[k] || pb[k] || (da && da[k]) || (db && db[k]) || !(ta[k] | tb[k])) continue;
      ++inf;
      agree += absDiff(va[k], vb[k]) <= btol;
    }
    return inf == 0 || 5 * agree >= 4 * inf;
  };

  const auto evalCellRow = [&](const Signature& sig, int ya, int yb, long long sigPos, const uint16_t* cellMask,
                               unsigned& agreeOut, unsigned& disOut, unsigned& texAgreeOut, unsigned& unmaskedOut) {
    const uint16_t* pa = &cellMask[size_t(std::min(ya / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
    const uint16_t* pb = &cellMask[size_t(std::min(yb / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
    const uint16_t *va = sig.cellRow(ya), *vb = sig.cellRow(yb);
    const uint16_t *ta = sig.cellTexRow(ya), *tb = sig.cellTexRow(yb);
    const uint32_t *ca = sig.sampleRow(ya), *cb = sig.sampleRow(yb);
    unsigned ag = 0, dis = 0, tag = 0, unm = 0;
    const auto span = [&](int lo, int hi) {
      for (int c = lo; c < hi; ++c) {
        if (pa[c] || pb[c]) continue;
        ++unm;
        const bool tex = (ta[c] | tb[c]) != 0;
        if (!tex && va[c] == vb[c] && ca[c] == cb[c]) continue;
        const bool same = absDiff(va[c], vb[c]) <= tol && (tex || plainSameColour(ca[c], cb[c]));
        if (!tex && same) continue;
        ag += same;
        dis += !same;
        tag += tex && same;
      }
    };
    if (!hasDyn_) {
      span(cellLo_, cellHi_);
    } else {
      const uint8_t* da = store_->has(sigPos + ya) ? store_->dynRow(sigPos + ya) : nullptr;
      const uint8_t* db = store_->has(sigPos + yb) ? store_->dynRow(sigPos + yb) : nullptr;
      for (int k = 0; k < B; ++k) {
        if ((da && da[k]) || (db && db[k])) continue;
        span(sig.bandLo[size_t(k)], sig.bandLo[size_t(k) + 1]);
      }
    }
    agreeOut = ag;
    disOut = dis;
    texAgreeOut = tag;
    unmaskedOut = unm;
  };

  std::vector<int> uniqPeers;
  uniqPeers.reserve(peerOffsets->size());
  for (int dp : *peerOffsets) {
    if (dp == 0 || dp == d || std::abs(dp) >= std::abs(d)) continue;
    if (std::find(uniqPeers.begin(), uniqPeers.end(), dp) == uniqPeers.end()) uniqPeers.push_back(dp);
  }
  constexpr int kMaxJointFullEvals = 64;
  int fullEvals = 0;
  for (int dPeer : uniqPeers) {
    const int qLo = std::max(0, -dPeer);
    const int qHi = std::min(H - L, H - L - dPeer);
    for (int qCur = qLo; qCur <= qHi; ++qCur) {
      const int qRef = qCur + dPeer;
      if (std::abs(qCur - y0) < kSamePlaceRows || std::abs(qRef - r0) < kSamePlaceRows) continue;
      int okProbes = 0, seen = 0;
      bool pass = true;
      for (int i : probes) {
        okProbes += bandRowMatch(cur, y0 + i, qCur + i, lastPos_ + d, curBandMask) ||
                    bandRowMatch(ref, r0 + i, qRef + i, lastPos_, refBandMask);
        ++seen;
        if ((seen == 4 && okProbes < 3) || (seen == 12 && okProbes < 9)) {
          pass = false;
          break;
        }
      }
      if (!pass || okProbes * 5 < seen * 4) continue;
      if (++fullEvals > kMaxJointFullEvals) return false;
      unsigned agree = 0, disagree = 0;
      int texRows = 0;
      const int maxStationarySpan = std::min(112, H / 4);
      int cResMin = H, cResMax = -1;
      int rResMin = H, rResMax = -1;
      const int totalSteps = (L + 1) / 2;
      const unsigned maxAllowedDis = unsigned(double(totalSteps) * double(activeCells) * (1.0 - jointMinRep) + 2.0);
      auto visitJoint = [&](int i) {
        unsigned ac = 0, dc = 0, tc = 0, uc = 0, ar = 0, dr = 0, tr = 0, ur = 0;
        evalCellRow(cur, y0 + i, qCur + i, lastPos_ + d, curCellMask, ac, dc, tc, uc);
        evalCellRow(ref, r0 + i, qRef + i, lastPos_, refCellMask, ar, dr, tr, ur);
        bool pickRef = false;
        if (uc == 0) {
          pickRef = ur > 0;
        } else if (ur > 0) {
          const uint64_t lhs = uint64_t(dr) * uint64_t(uc);
          const uint64_t rhs = uint64_t(dc) * uint64_t(ur);
          pickRef = (lhs < rhs) || (lhs == rhs && (dr < dc || (dr == dc && ar > ac)));
        }
        if (pickRef && dc > 0) {
          const int sy = qCur + i;
          cResMin = std::min(cResMin, sy);
          cResMax = std::max(cResMax, sy);
        } else if (!pickRef && dr > 0) {
          const int sy = qRef + i;
          rResMin = std::min(rResMin, sy);
          rResMax = std::max(rResMax, sy);
        }
        agree += pickRef ? ar : ac;
        disagree += pickRef ? dr : dc;
        texRows += (pickRef ? tr : tc) >= 2;
      };
      auto stationarySpanOk = [&]() {
        if (cResMax >= 0 && cResMax - cResMin > maxStationarySpan) return false;
        if (rResMax >= 0 && rResMax - rResMin > maxStationarySpan) return false;
        if (cResMax >= 0 && rResMax >= 0) {
          const int lo = std::min(cResMin, rResMin);
          const int hi = std::max(cResMax, rResMax);
          if (hi - lo > maxStationarySpan) return false;
        }
        return true;
      };
      bool aborted = false;
      for (int i = 0; i < L; i += 16) {
        visitJoint(i);
        if (disagree > maxAllowedDis || !stationarySpanOk()) {
          aborted = true;
          break;
        }
      }
      if (aborted) continue;
      for (int i = 0; i < L; i += 2) {
        if ((i & 15) == 0) continue;
        visitJoint(i);
        if (disagree > maxAllowedDis || !stationarySpanOk()) {
          aborted = true;
          break;
        }
      }
      if (aborted) continue;
      if (cResMax >= 0 && rResMax >= 0) {
        const int gap = std::max(cResMin, rResMin) - std::min(cResMax, rResMax);
        if (gap > 16) continue;
      }
      const unsigned inf = agree + disagree;
      if (texRows >= minTexRows && inf >= minInf && double(agree) / double(inf) >= jointMinRep) return true;
    }
  }
  return false;
}

// Whether a place found again (after skipped frames) has a look-alike: the
// whole image is looked through, and another accepted place that fits within
// recoverTie of the place's own fit there (its cells against the image; 0
// when the lookup does not find the place itself) means the frame could be
// either, or neither (content the image does not hold, such as numbered
// paragraphs below a blank stretch that look like those above it). Run only
// for a place about to be taken, so its cost (a coarse look at every row of
// the image, then up to 16 places by cells) does not come every lost frame.
bool ScrollTracker::lookAlike(const Signature& cur, long long pos, const std::vector<long long>& known) const {
  const std::vector<Candidate> found = searchStore(cur, pos, top_ - height_, bottom_, 16);
  // Each on the same rows of the frame, those the place has inside the
  // image: at the image's edge a few rows agree all too easily, and the
  // others, on all their rows, would show more of what differs.
  const int y0 = int(std::clamp<long long>(top_ - pos, 0, height_)), y1 = int(std::clamp<long long>(bottom_ - pos, 0, height_));
  StoreFit own;
  const double fit = storeCells(cur, pos, y0, y1, &own);
  // Where the image has the place written (it can judge), the frame must
  // agree with it on enough rows: an exact match on a few rows (the rest
  // of the place blank) is no evidence. Where it holds next to nothing
  // written yet (the first frames' cells wait), the pair's word stands.
  if (own.written * 10 >= own.cells * 3 && own.rows < opts_.minEvidenceRows) return true;
  const int d = int(pos - lastPos_);
  for (const Candidate& f : found) {
    if (!f.accepted || std::abs(f.d - d) < kSamePlaceRows) continue;
    // A place the pair found too is another layer of this frame, not a look-alike.
    if (std::any_of(known.begin(), known.end(), [&](long long k) { return std::llabs(k - (lastPos_ + f.d)) < kSamePlaceRows; })) continue;
    if (storeCells(cur, lastPos_ + f.d, y0, y1, nullptr) >= fit - opts_.recoverTie) return true;
  }
  return false;
}

// The share of the frame's informative cells of rows [y0, y1) that agree with
// the image's written cells when the frame is at pos (0 with none).
double ScrollTracker::storeCells(const Signature& cur, long long pos, int y0, int y1, StoreFit* fitOut) const {
  StoreFit local;
  StoreFit& fo = fitOut ? *fitOut : local;
  fo = {};
  if (y1 <= y0) return 0;
  std::vector<uint16_t> sigs;
  std::vector<uint8_t> have;
  storeCellSigs(pos + y0, y1 - y0, sigs, have);
  const int C = cur.cells, B = cur.bands;
  const unsigned tol = unsigned(opts_.cellTolerance);
  unsigned agree = 0, inf = 0;
  for (int y = y0; y < y1; ++y) {
    const long long p = pos + y;
    const uint8_t* sd = store_->has(p) ? store_->dynRow(p) : nullptr;
    if (!have[size_t(y - y0)]) {
      for (int k = 0; k < B; ++k)
        if (!sd || !sd[k]) fo.cells += cur.bandLo[size_t(k) + 1] - cur.bandLo[size_t(k)];
      continue;
    }
    const uint16_t* sig = &sigs[size_t(y - y0) * C];
    const uint16_t* a = cur.cellRow(y);
    const uint16_t* ta = cur.cellTexRow(y);
    const uint16_t* inc = &cellIncl_[size_t(y) * C];
    unsigned rowAgree = 0;
    for (int k = 0; k < B; ++k) {
      if (sd && sd[k]) continue;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        ++fo.cells;
        if (store_->level(p, c) == 0) continue;
        ++fo.written;
        if (!inc[c] || !ta[c]) continue;
        ++inf;
        const bool ok = absDiff(a[c], sig[size_t(c)]) <= tol;
        agree += ok;
        rowAgree += ok;
      }
    }
    fo.rows += rowAgree >= 2;
  }
  return inf ? double(agree) / inf : 0.0;
}

// A repeated picture can hide the label that distinguishes its copies
// in a whole-frame average. Check both missing and added detail without
// changing storeCells' vote. In a second, independently matched frame,
// compare only conflicts that travel with the proposed page movement.
bool ScrollTracker::recoveryConflict(const Signature& cur, long long at, const Signature* previous, int step) const {
  const Signature& ref = *last_;
  std::vector<uint16_t> sigs;
  std::vector<uint8_t> have;
  const bool reference = at == lastPos_;
  if (!reference) storeCellSigs(at, height_, sigs, have);
  int conflicts = 0;
  const unsigned tol = unsigned(opts_.cellTolerance);
  const auto visible = [&](int y, int x) {
    return y >= 0 && y < height_ && !closed16_[size_t(y / opts_.blockRows) * cells_ + x];
  };
  // A solid bar can agree both on screen and at the proposed page
  // offset in its interior. Only discount a stationary run when a
  // visible edge disproves that movement in at least one direction.
  // A missing label on the page's own background has no such edge.
  std::vector<uint8_t> fixed;
  if (previous) {
    fixed.resize(size_t(height_) * cells_);
    for (int x = cellLo_; x < cellHi_; ++x) {
      for (int y = 0; y < height_;) {
        const int start = y;
        const unsigned shade = cur.cellRow(y)[x];
        bool edge = false;
        for (; y < height_; ++y) {
          const unsigned a = cur.cellRow(y)[x], b = previous->cellRow(y)[x];
          if (!visible(y, x) || absDiff(a, shade) > tol || absDiff(a, b) > tol) break;
          // An edge behind an excluded bar cannot prove the run stayed put.
          if ((visible(y + step, x) && absDiff(a, previous->cellRow(y + step)[x]) > tol) ||
              (visible(y - step, x) && absDiff(b, cur.cellRow(y - step)[x]) > tol))
            edge = true;
        }
        if (edge)
          for (int row = start; row < y; ++row) fixed[size_t(row) * cells_ + x] = 1;
        if (y == start) ++y;
      }
    }
  }
  for (int y = 0; y < height_; ++y) {
    if (previous && (y + step < 0 || y + step >= height_)) continue;
    const long long p = at + y;
    if (!reference && !have[size_t(y)]) continue;
    const uint8_t* dyn = store_->has(p) ? store_->dynRow(p) : nullptr;
    int shown = 0, different = 0, missing = 0;
    for (int k = 0; k < cur.bands; ++k) {
      if (dyn && dyn[k]) continue;
      for (int x = cur.bandLo[k]; x < cur.bandLo[k + 1]; ++x) {
        const size_t i = size_t(y) * cells_ + x;
        if (!visible(y, x) || (previous && (fixed[i] || !visible(y + step, x)))) continue;
        const unsigned value = cur.cellRow(y)[x];
        unsigned saved;
        if (reference) {
          saved = ref.cellRow(y)[x];
        } else if (store_->level(p, x)) {
          saved = sigs[i];
        } else if (store_->lead(p, x) >= 2 && store_->leadFromArea(p, x)) {
          saved = 64u * store_->plainVal[size_t(p - store_->origin) * cells_ + x];
        } else continue;
        const bool differs = absDiff(value, saved) > tol;
        if (!differs && !cur.cellTexRow(y)[x]) continue;
        if (differs && previous && absDiff(value, previous->cellRow(y + step)[x]) > tol) continue;
        ++shown;
        different += differs;
        // A missing label leaves plain cells. Detail elsewhere on this
        // row must not drown out the loss of a broad strip of ink.
        if (differs && !cur.cellTexRow(y)[x] && y > 0) {
          const bool ink = reference ? ref.cellTexRow(y)[x]
              : have[size_t(y - 1)] && store_->level(p, x) && store_->level(p - 1, x) &&
                    absDiff(saved, sigs[i - cells_]) > tol;
          missing += ink;
        }
      }
    }
    const int width = cellHi_ - cellLo_;
    if (8 * different >= width && (shown - different < opts_.recoverKeepShare * shown || 8 * missing >= width) &&
        ++conflicts >= opts_.blockRows) return true;
  }
  return false;
}

// Whether the image shows, where the tracker put a frame, what the frame
// shows. The pair of frames cannot tell: after one join at a place that looks
// alike every later pair agrees, and so does a page that moved by a whole
// number of its stripes and was taken for standing still. The other
// comparisons with the image judge a movement, so they leave out what did not
// change since the last frame; at Done nothing changed, and they would compare
// nothing. This one takes the image's own pixels and every cell with texture
// on either side, and flat ones where they differ: a bar code or a block of
// colour is flat but for its edges.
// What changes by itself (a playing film, a side bar at a pace of its own) or
// stays while the page moves (a header) is no evidence against the image.
// With `before`, a frame that moved: only cells that agree with the frame
// before, moved by the page's step. Without it, the frame at Done: only cells
// at rest for kRestMs, and one that has not changed since the page was last
// placed further on is as it was then, whatever the image holds.
// Twice the cell tolerance: text drawn anew with other antialiasing is the
// same text (kRedrawTolerance).
ScrollTracker::ImageFit ScrollTracker::imageFit(const Signature& cur, long long pos, const Signature* before, int step) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  std::vector<uint16_t> sigs;
  std::vector<uint8_t> have;
  // With the rows above and below it, for the image's own texture.
  storeCellSigs(pos - 1, H + 2, sigs, have);
  const unsigned same = unsigned(opts_.cellTolerance) / 4, tol = kRedrawTolerance * unsigned(opts_.cellTolerance);
  const unsigned texture = unsigned(opts_.cellTexture);
  const auto written = [&](long long p, int c) { return store_->level(p, c) > 0 || store_->plain(p, c); };
  struct Count {
    int cells = 0, agree = 0;
    bool off() const { return cells > 0 && 10 * (cells - agree) >= cells; }
  };
  std::vector<Count> rows(size_t((H + kTileRows - 1) / kTileRows)), bands(static_cast<size_t>(B));
  // step is 0 without a frame before.
  for (int y = std::max(0, -step); y < std::min(H, H - step); ++y) {
    if (!have[size_t(y) + 1]) continue;
    const long long p = pos + y;
    const uint16_t* a = cur.cellRow(y);
    const uint16_t* ta = cur.cellTexRow(y);
    const uint16_t* was = before ? before->cellRow(y + step) : nullptr;
    const uint32_t* since = &steadyAt_[size_t(y) * C];
    const uint16_t* image = &sigs[(size_t(y) + 1) * C];
    const uint16_t* pin = &closed16_[size_t(y / opts_.blockRows) * C];
    const uint8_t* dyn = store_->dynRow(p);
    for (int k = 0; k < B; ++k) {
      if (dyn[k]) continue;
      Count n;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        if (was ? absDiff(a[c], was[c]) > same : steadyNow_ - since[c] < kRestMs) continue;
        if (pin[c] || !written(p, c)) continue;
        const auto edge = [&](int row) {
          return have[size_t(row)] && written(pos - 1 + row, c) && absDiff(image[c], sigs[size_t(row) * C + c]) >= texture;
        };
        const bool ok = absDiff(a[c], image[c]) <= tol || (!was && steadyNow_ - since[c] >= steadyNow_ - movedAt_);
        if (ok && !ta[c] && !edge(y) && !edge(y + 2)) continue;
        ++n.cells;
        n.agree += ok;
      }
      for (Count* sum : {&rows[size_t(y / kTileRows)], &bands[size_t(k)]}) {
        sum->cells += n.cells;
        sum->agree += n.agree;
      }
    }
  }
  ImageFit fit;
  fit.tileRows = int(rows.size());
  for (const Count& n : rows) {
    fit.cells += n.cells;
    fit.agree += n.agree;
    fit.rows += n.cells > 0;
    fit.rowsOff += n.off();
  }
  for (const Count& n : bands) {
    fit.bands += n.cells > 0;
    fit.bandsOff += n.off();
  }
  return fit;
}

// A frame that shows other rows than the image differs nearly all over. What
// changes at its own place (a caret, a header that sticks, a side bar, a film
// over part of the screen) differs in some rows of tiles or in some bands.
// Over 160 recorded captures of real pages no frame differed in more than 72%
// of the rows (side bars and a header that fade in, though in 81% of the
// bands); the last frames of #2828 and #2819 differ in 95% or more.
bool ScrollTracker::mismatches(const ImageFit& fit) {
  return 3 * fit.rows >= fit.tileRows && fit.agree < 0.92 * fit.cells && fit.rowsOff >= 0.80 * fit.rows &&
         fit.bandsOff >= 0.40 * fit.bands;
}

// Whether a step may have joined two screens that only look alike (#3006):
// the page moved further than a screen between two frames, so no place is
// right, and the frame was put where part of it fits (the same column of
// boxes, a bar at the page's foot like the one at its head). `agree` is the
// share of what was compared that agreed. A step the page really made agrees
// nearly all over, or whole bands and rows of tiles do beside what changes by
// itself: films, advertisements. Two places that look alike differ here and
// there in all of them. Not doubted: a page that moves on as fast as before,
// a short step, and the first ones, where a header that stays still counts as
// a difference.
bool ScrollTracker::doubtfulStep(const Signature& cur, const Signature& ref, int d, double agree) const {
  const int H = cur.h, C = cur.cells, B = cur.bands;
  if (agree >= kSureStep || totals_.placed < kFirstSteps || 5 * std::abs(d) < 2 * H || std::abs(d - lastMove_) <= 2 ||
      std::abs(d) >= H)
    return false;
  const unsigned same = unsigned(opts_.cellTolerance) / 4, tol = kRedrawTolerance * unsigned(opts_.cellTolerance);
  struct Count {
    int cells = 0, off = 0;
    bool whole() const { return 50 * off <= cells; }
  };
  std::vector<Count> rows(size_t((H + kTileRows - 1) / kTileRows)), bands(static_cast<size_t>(B));
  std::vector<int> tiles(rows.size() * size_t(B));
  int cells = 0, staticCells = 0, staticOff = 0;
  const int y0 = std::max(0, -d), y1 = std::min(H, H - d);
  for (int y = y0; y < y1; ++y) {
    const uint16_t* a = cur.cellRow(y);
    const uint16_t* b = ref.cellRow(y + d);
    const uint16_t* there = ref.cellRow(y);
    const uint16_t* ta = cur.cellTexRow(y);
    const uint16_t* tb = ref.cellTexRow(y + d);
    const size_t row = size_t(y / opts_.blockRows) * C, rowRef = size_t((y + d) / opts_.blockRows) * C;
    const long long pRef = lastPos_ + y + d;
    const uint8_t* sd = (hasDyn_ && store_->has(pRef)) ? store_->dynRow(pRef) : nullptr;
    for (int k = 0; k < B; ++k) {
      Count n;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        if (closed16_[row + c] || closed16_[rowRef + c] || exclRef_[rowRef + c] || (!ta[c] && !tb[c])) continue;
        const bool off = absDiff(a[c], b[c]) > tol;
        if (off && !exclRef_[row + c] && absDiff(a[c], there[c]) <= same) continue;  // it stayed where it was
        ++n.cells;
        n.off += off;
      }
      for (Count* sum : {&rows[size_t(y / kTileRows)], &bands[size_t(k)]}) {
        sum->cells += n.cells;
        sum->off += n.off;
      }
      tiles[size_t(y / kTileRows) * size_t(B) + size_t(k)] += n.cells;
      cells += n.cells;
      if (!(sd && sd[k])) {
        staticCells += n.cells;
        staticOff += n.off;
      }
    }
  }
  int whole = 0;
  for (size_t r = 0; r < rows.size(); ++r)
    for (size_t k = 0; k < bands.size(); ++k)
      if (rows[r].whole() || bands[k].whole()) whole += tiles[r * bands.size() + k];
  if (whole < kAgreesThroughout * cells) return true;
  if (staticCells < 32 || staticCells - staticOff >= kSureStep * staticCells) return false;

  // Whole bands agreed, yet at least 5% of static cells still disagreed even
  // at redraw tolerance. Check whether the agreeing content repeats elsewhere
  // in the frame, the reference frame, or the written store (#3006).
  struct SampleRow {
    int y = 0;
    std::vector<int> cols;
    std::vector<int> bands;
  };
  const int rowStep = std::max(4, (y1 - y0) / 160);
  std::vector<SampleRow> sampleRows;
  sampleRows.reserve(size_t((y1 - y0 + rowStep - 1) / rowStep));
  int agSampled = 0, agBSampled = 0;
  for (int y = y0; y < y1; y += rowStep) {
    const uint16_t* a = cur.cellRow(y);
    const uint16_t* b = ref.cellRow(y + d);
    const uint16_t* ta = cur.cellTexRow(y);
    const uint16_t* tb = ref.cellTexRow(y + d);
    const uint16_t* bt = cur.bandTexRow(y);
    const size_t row = size_t(y / opts_.blockRows) * C, rowRef = size_t((y + d) / opts_.blockRows) * C;
    const long long pRef = lastPos_ + y + d;
    const uint8_t* sd = (hasDyn_ && store_->has(pRef)) ? store_->dynRow(pRef) : nullptr;
    SampleRow sr;
    sr.y = y;
    for (int k = 0; k < B; ++k) {
      if (sd && sd[k]) continue;
      int bandTex = 0, bandAg = 0;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        if (closed16_[row + c] || closed16_[rowRef + c] || exclRef_[rowRef + c] || (!ta[c] && !tb[c])) continue;
        ++bandTex;
        if (absDiff(a[c], b[c]) <= tol) {
          sr.cols.push_back(c);
          ++bandAg;
          ++agSampled;
        }
      }
      if (bt[k] && (bands[size_t(k)].whole() || 4 * bands[size_t(k)].off <= bands[size_t(k)].cells) && bandTex > 0 &&
          bandAg == bandTex) {
        sr.bands.push_back(k);
        ++agBSampled;
      }
    }
    if (!sr.cols.empty() || !sr.bands.empty()) sampleRows.push_back(std::move(sr));
  }
  if (agSampled < 48) return false;
  const int minCov = std::max(48, agSampled / 2);
  const unsigned ctol = unsigned(opts_.cellTolerance);

  std::vector<int> pref(sampleRows.size() + 1, 0);
  for (size_t i = 0; i < sampleRows.size(); ++i) pref[i + 1] = pref[i] + int(sampleRows[i].cols.size());
  const auto repeatsInFrame = [&](const Signature& sig, int shiftToCur) {
    for (int s = kMinRepeatShift; s < H - 32; ++s) {
      for (const int dir : {-1, 1}) {
        const int shift = shiftToCur + dir * s;
        const auto itLo = std::lower_bound(sampleRows.begin(), sampleRows.end(), -shift,
                                           [](const SampleRow& r, int v) { return r.y < v; });
        const auto itHi = std::lower_bound(itLo, sampleRows.end(), H - shift,
                                           [](const SampleRow& r, int v) { return r.y < v; });
        const size_t lo = size_t(itLo - sampleRows.begin()), hi = size_t(itHi - sampleRows.begin());
        const int inBounds = pref[hi] - pref[lo];
        if (inBounds < minCov) continue;
        const int maxBad = inBounds / 10;
        int bad = 0;
        for (size_t i = lo; i < hi && bad <= maxBad; ++i) {
          const int y = sampleRows[i].y + shiftToCur;
          const int z = y + dir * s;
          const uint16_t* ry = sig.cellRow(y);
          const uint16_t* rz = sig.cellRow(z);
          const uint16_t* tz = sig.cellTexRow(z);
          for (int c : sampleRows[i].cols) {
            bad += !(tz[c] && absDiff(ry[c], rz[c]) <= ctol);
            if (bad > maxBad) break;
          }
        }
        if (bad <= maxBad) return true;
      }
    }
    return false;
  };
  if (repeatsInFrame(cur, 0) || repeatsInFrame(ref, d)) return true;

  if (agBSampled >= 16) {
    const long long pos = lastPos_ + d;
    const long long sLo = std::max(top_ - y0, pos - kRepeatStoreWindow);
    const long long sHi = std::min(bottom_ - y1, pos + kRepeatStoreWindow);
    const int minBCov = std::max(16, agBSampled / 2);
    const unsigned btol = unsigned(bandTol_);
    struct Peak {
      double share = 0;
      long long sp = 0;
    };
    std::vector<Peak> peaks;
    for (long long sp = sLo; sp <= sHi; ++sp) {
      if (std::llabs(sp - pos) < kMinRepeatShift) continue;
      int seen = 0, inf = 0, bad = 0;
      for (const SampleRow& sr : sampleRows) {
        if (sr.bands.empty()) continue;
        const long long p = sp + sr.y;
        if (!store_->has(p)) {
          seen += int(sr.bands.size());
          if (inf + (agBSampled - seen) < minBCov) break;
          continue;
        }
        const uint16_t* sb = store_->bandRow(p);
        const uint16_t* sv = store_->validRow(p);
        const uint16_t* st = store_->texRow(p);
        const uint16_t* cb = cur.bandRow(sr.y);
        for (int k : sr.bands) {
          ++seen;
          if (!sv[k]) continue;
          ++inf;
          bad += !(st[k] && absDiff(cb[k], sb[k]) <= btol);
        }
        const int rem = agBSampled - seen;
        if (inf + rem < minBCov || 10 * bad > inf + rem) break;
      }
      if (inf < minBCov || 10 * bad > inf) continue;
      const double share = double(inf - bad) / inf;
      if (!peaks.empty() && sp - peaks.back().sp < kMinRepeatShift) {
        if (share > peaks.back().share) peaks.back() = {share, sp};
      } else {
        peaks.push_back({share, sp});
      }
    }
    if (!peaks.empty()) {
      std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) { return a.share > b.share; });
      if (peaks.size() > 8) peaks.resize(8);
      const int P = opts_.cellPx;
      std::vector<uint8_t> rowBuf(size_t(width_) * 4);
      for (const Peak& pk : peaks) {
        for (const int delta : {0, -1, 1}) {
          const long long sp = pk.sp + delta;
          if (std::llabs(sp - pos) < kMinRepeatShift) continue;
          int cInf = 0, cAg = 0;
          for (const SampleRow& sr : sampleRows) {
            if (sr.cols.empty()) continue;
            const long long p = sp + sr.y;
            if (!store_->has(p) || !canvas_.readRow(p, rowBuf.data())) continue;
            const uint16_t* ry = cur.cellRow(sr.y);
            for (int c : sr.cols) {
              if (store_->level(p, c) == 0) continue;
              const int x0 = c * P, x1 = std::min(width_, x0 + P);
              unsigned sum = 0;
              for (int x = x0; x < x1; ++x)
                sum += unsigned(rowBuf[size_t(4 * x)]) + 2u * rowBuf[size_t(4 * x + 1)] + rowBuf[size_t(4 * x + 2)];
              const uint16_t sig = uint16_t(sum * 16u / unsigned(x1 - x0));
              ++cInf;
              cAg += absDiff(ry[c], sig) <= ctol;
            }
          }
          if (cInf >= minCov && 10 * cAg >= 9 * cInf) return true;
        }
      }
    }
  }
  return false;
}

// Whether the frame may belong on the other side of the last one (#2804). A strip
// that appears again (a heading, an advertisement) fits the first screen's top to
// the second screen's bottom in every cell, and one step down can put the second
// screen above the first. The page's own step can agree a little less, where
// something changed, or in part of a row only. The pixels can't tell the two apart,
// so nothing is placed by this: it says that another step has about as much for it.
// That step is one of the pair's accepted `places`, judged on the cells outside the
// strip, where it must agree but for one spot. A place that a page of similar rows
// offers differs all over, in every row's number, and one whose overlap repeats says
// nothing. Asked only where the frame shares less than half a screen with the last one
// and with the image, and neither the driver nor the pace of the last step expects it.
bool ScrollTracker::orderUnsure(const Signature& cur, const Signature& ref, const std::vector<Candidate>& places,
                                const Candidate& strip) const {
  const int H = height_, d = strip.d;
  const long long pos = lastPos_ + d;
  if (2 * std::abs(d) <= H || std::abs(d) >= H || 2 * (std::min(bottom_, pos + H) - std::max(top_, pos)) >= H) return false;
  const int from = std::max(0, -d), to = std::min(H, H - d);
  const int proof = std::accumulate(strip.tileAgree.begin(), strip.tileAgree.end(), 0);
  const size_t B = bandLo_.size() - 1;
  for (const Candidate& c : places) {
    if (!c.accepted || c.d == 0 || std::abs(c.d - d) < kSamePlaceRows) continue;
    int agree = 0, compared = 0, rows = 0, rowsOff = 0;
    for (size_t tr = 0; tr < c.rowVerdicts.size(); ++tr) {
      if (int(tr + 1) * kTileRows > from && int(tr) * kTileRows < to) continue;
      rows += c.rowVerdicts[tr] != 0;
      rowsOff += c.rowVerdicts[tr] == 2;
      for (size_t t = tr * B; t < (tr + 1) * B; ++t) agree += c.tileAgree[t], compared += c.tileInf[t];
    }
    if (rowsOff <= kOneSpot * rows && agree >= opts_.recoverCells * compared && kLessProof * agree >= proof &&
        !overlapRepeats(cur, ref, c.d))
      return true;
  }
  return fitsBetweenRows(cur, ref, d);
}

// At a fractional scale the page moves by parts of a row, and no whole step
// agrees. Drawn between two rows, a cell lies between what those rows showed.
// Whether one of the two screens does so over a wider overlap than the strip that
// step `d` shares (#2804).
bool ScrollTracker::fitsBetweenRows(const Signature& cur, const Signature& ref, int strip) const {
  const int H = height_, B = cur.bands, dmax = H - kWiderTimes * (H - std::abs(strip));
  if (dmax < 1) return false;
  const auto lies = [](int v, int a, int b, int tol) { return v >= std::min(a, b) - tol && v <= std::max(a, b) + tol; };
  // Row y of `in` between the rows y + d and y + d + 1 of `of`, outside the strip,
  // which is not asked: first by bands on a few rows for every step, then by cells
  // on every row for the best steps.
  const auto fits = [&](const Signature& in, const Signature& of, int first, const std::vector<uint16_t>& incl,
                        const std::vector<uint8_t>& excluded) {
    const auto compared = [&](int y, int d) {
      return y + d >= 0 && y + d + 1 < H && (y < first || y >= first + H - std::abs(strip));
    };
    std::vector<std::pair<double, int>> steps;
    for (int d = -dmax; d < dmax; ++d) {
      int shown = 0, between = 0;
      for (const int y : anchors_) {
        if (!compared(y, d)) continue;
        const uint16_t *v = in.bandRow(y), *t = in.bandTexRow(y), *a = of.bandRow(y + d), *b = of.bandRow(y + d + 1);
        for (int k = 0; k < B; ++k) {
          const int counts = t[k] && incl[size_t(y) * B + k];
          shown += counts;
          between += counts && lies(v[k], a[k], b[k], bandTol_);
        }
      }
      if (shown >= 4 * opts_.minEvidenceRows) steps.emplace_back(double(between) / shown, d);
    }
    const size_t looks = std::min(kBetweenLooks, steps.size());
    std::partial_sort(steps.begin(), steps.begin() + std::ptrdiff_t(looks), steps.end(), std::greater<>());
    for (size_t i = 0; i < looks; ++i) {
      const int d = steps[i].second;
      int shown = 0, between = 0, above = 0, below = 0;
      for (int y = 0; y < H; ++y) {
        if (!compared(y, d)) continue;
        const uint16_t *v = in.cellRow(y), *t = in.cellTexRow(y), *a = of.cellRow(y + d), *b = of.cellRow(y + d + 1);
        const size_t block = size_t(y / opts_.blockRows) * cells_;
        for (int c = cellLo_; c < cellHi_; ++c) {
          if (!t[c] || closed_[block + c] || excluded[block + c]) continue;
          ++shown;
          between += lies(v[c], a[c], b[c], opts_.cellTolerance);
          above += std::abs(v[c] - a[c]) <= opts_.cellTolerance;
          below += std::abs(v[c] - b[c]) <= opts_.cellTolerance;
        }
      }
      // On a page of similar rows a whole step agrees nearly as well: that is no blur.
      if (shown >= 4 * opts_.minEvidenceRows && between >= kBetweenRows * shown &&
          std::max(above, below) <= kOnOneRow * shown && 2 * (shown - between) <= shown - std::max(above, below))
        return true;
    }
    return false;
  };
  return fits(cur, ref, std::max(0, -strip), bandIncl_, excl_) || fits(ref, cur, std::max(0, strip), refBandIncl_, exclRef_);
}

// Remembers since when each cell of the screen looks as it does. A change
// counts from what the cell looked like when it last changed, not from the
// frame before, so that a slow one adds up.
void ScrollTracker::noteSteady(const Signature& cur) {
  // Every frame is later than the one before: a capture gives its first frame
  // the time at which it starts to follow, and the second can have come before
  // that. A frame without a time counts as a twenty-fifth of a second.
  if (frameAt_ < 0) {
    steadyNow_ += 40;
  } else {
    if (firstAt_ < 0) firstAt_ = frameAt_;
    steadyNow_ = std::max(steadyNow_ + 1, uint32_t(std::max(0LL, frameAt_ - firstAt_)));
  }
  const size_t n = cur.cell.size();
  if (steady_.size() != n) {
    steady_ = cur.cell;
    steadyAt_.assign(n, steadyNow_);
    return;
  }
  const unsigned same = unsigned(opts_.cellTolerance) / 4;
  for (size_t i = 0; i < n; ++i) {
    if (absDiff(cur.cell[i], steady_[i]) <= same) continue;
    steady_[i] = cur.cell[i];
    steadyAt_[i] = steadyNow_;
  }
}

// A see-through bar that stays on the screen (a page's blurred header, #3842)
// changes the text that passes under it, and only its labels are pinned: between
// them the page seems to change. What tells it from a video is where the change
// ends. A video's edge moves with the page, the bar's stays where it is on the
// screen. A row that changed was on either side of the bar's edge in the two
// frames, so each pair says between which two rows of the screen the edge lies,
// and for a bar all pairs agree on one place. Kept for each band and for the
// screen's top and bottom.
void ScrollTracker::watchVeils(const std::vector<uint8_t>& rows, long long curPos, int dp) {
  const int H = height_, B = int(bandLo_.size()) - 1;
  if (veils_.empty()) veils_.resize(size_t(B) * 2);
  // Rows without text that a change may go on behind (the space between two
  // lines), and rows of text that agree again before it is over.
  constexpr int kGap = 24, kAgain = 3;
  for (int k = 0; k < B; ++k)
    for (const int side : {0, 1}) {
      Veil& v = veils_[size_t(k) * 2 + size_t(side)];
      const auto state = [&](int i) { return rows[size_t(side ? H - 1 - i : i) * size_t(B) + size_t(k)]; };
      int inner = -1, agreed = 0;
      for (int i = 0; i < H; ++i) {
        const uint8_t s = state(i);
        if (s == 1) {
          inner = i;
          agreed = 0;
        } else if (inner >= 0 && ((agreed += s == 2) >= kAgain || i - inner > kGap)) {
          break;
        } else if (inner < 0 && i > H / 2) {
          break;
        }
      }
      // Text that keeps its look across every row the edge may be at: there is
      // no bar there (any more).
      if (v.fits > 0 && dp != 0) {
        const int step = std::abs(dp);
        const auto crossing = [&](int from, int what) {
          const int y = dp > 0 ? from : from + step;
          return from >= 0 && from + step < H && rows[size_t(y) * size_t(B) + size_t(k)] == what;
        };
        int same = 0, other = 0;
        for (int from = v.lo - step; from < v.lo; ++from) {
          same += crossing(from, 2);
          other += crossing(from, 1);
        }
        const auto gone = [&] { return same >= 2 * kAgain && same > other; };
        bool none = gone();
        for (int edge = v.lo; none && edge < v.hi; ++edge) {
          same += crossing(edge, 2) - crossing(edge - step, 2);
          other += crossing(edge, 1) - crossing(edge - step, 1);
          none = gone();
        }
        if (none) v = Veil{};
      }
      const int y = side ? H - 1 - inner : inner;
      v.innerFrom = inner < 0 ? -1 : std::min(y, y + dp);
      v.innerTo = inner < 0 ? H : std::max(y, y + dp);
      if (inner < 0 || dp == 0) continue;
      const int lo = std::min(y, y + dp) + 1, hi = std::max(y, y + dp);
      const int newLo = std::max(lo, v.lo), newHi = std::min(hi, v.hi);
      if (v.fits > 0 && newLo <= newHi) {
        v.lo = newLo;
        v.hi = newHi;
        v.minPos = std::min({v.minPos, curPos, curPos - dp});
        v.maxPos = std::max({v.maxPos, curPos, curPos - dp});
        ++v.fits;
        v.moved = false;
      } else if (!v.sure()) {
        // The change's edge moved: not a bar's. The next pair is held against
        // the place this one gives.
        const bool moved = v.fits > 0;
        v = Veil{lo, hi, std::min(curPos, curPos - dp), std::max(curPos, curPos - dp), 1, moved, v.innerFrom, v.innerTo};
      }
    }
  if (dp == 0) return;
  // A bar is wide and its edge straight: bands beside each other agree on one
  // place, those behind a label, which show nothing of it, between them. One
  // band by itself is a box on the page that scrolls or plays.
  constexpr int kBarBands = 3, kBarGap = 6;
  bars_.assign(size_t(B) * 2, Bar{});
  barKnown_.resize(size_t(B) * 2);
  for (const int side : {0, 1})
    for (int k = 0; k < B;) {
      const auto at = [&](int j) -> const Veil& { return veils_[size_t(j) * 2 + size_t(side)]; };
      const auto shows = [&](int j) { return at(j).fits > 0 && !at(j).moved; };
      if (!shows(k)) {
        ++k;
        continue;
      }
      Bar bar{at(k).lo, at(k).hi, false};
      int last = k, bands = 1, sure = at(k).sure();
      for (int j = k + 1; j < B && j - last <= kBarGap; ++j) {
        if (!shows(j)) continue;
        const int lo = std::max(bar.lo, at(j).lo), hi = std::min(bar.hi, at(j).hi);
        if (lo > hi) continue;
        bar.lo = lo;
        bar.hi = hi;
        last = j;
        ++bands;
        sure += at(j).sure();
      }
      bar.sure = sure >= kBarBands;
      // And it lies along the screen's edge.
      if (bands < kBarBands || (side ? 4 * bar.hi < 3 * H : 4 * bar.lo > H)) {
        k = last + 1;  // not from its next band: that finds chance groups in a video
        continue;
      }
      const bool fromStart = bar.sure && startFits(k, last, side, bar);
      for (int j = k; j <= last; ++j) {
        bars_[size_t(j) * 2 + size_t(side)] = bar;
        uint8_t& known = barKnown_[size_t(j) * 2 + size_t(side)];
        if (!bar.sure || known) continue;
        known = 1;
        // In the capture's first frames, the rows that came in from under it
        // until now were taken for the clear page, and so were those it
        // covered in the first one.
        if (bottom_ - top_ > H + H / 2) continue;
        const bool cameIn = (dp > 0) == (side == 1);
        long long from = top_, to = bottom_;
        if (side)
          from = (cameIn ? at(j).minPos : at(j).maxPos) + bar.lo;
        else
          to = (cameIn ? at(j).maxPos : at(j).minPos) + bar.hi;
        for (long long p = from; at(j).fits > 0 && p < to; ++p) doubt(p, j);
        if (fromStart) restoreStart(j, side, bar);
      }
      k = last + 1;
    }
}

// A band of a page row that was first seen under such a bar keeps what the
// image has only until a clear look at it.
void ScrollTracker::doubt(long long p, int k) {
  if (!store_->has(p)) return;
  uint64_t* again = &store_->again[size_t(p - store_->origin) * size_t(store_->words)];
  const int last = int(bandLo_.size()) - 2;
  for (int c = k ? bandLo_[size_t(k)] : 0; c < (k == last ? cells_ : bandLo_[size_t(k) + 1]); ++c)
    again[c >> 6] |= 1ull << (c & 63);
}

// How far the capture went from its first frame, towards what the bar at that
// side of the screen covers; 0 where that frame is not kept.
long long ScrollTracker::startWent(int side) const {
  return start_.pixels.empty() ? 0 : side ? start_.low - start_.pos : start_.high - start_.pos;
}

// Whether the frame the capture started with still shows the page the image has
// next to the rows restoreStart() would write in the bands k0 to k1: not where
// the page changed since, a step was placed wrong, or nothing is there to tell.
bool ScrollTracker::startFits(int k0, int k1, int side, const Bar& bar) const {
  constexpr int kBeside = 128;
  const long long went = startWent(side);
  if (went == 0) return false;
  const int P = opts_.cellPx, from = int(side ? bar.lo + went - kBarLine - kBeside : bar.hi + went + kBarLine);
  const int c0 = k0 ? bandLo_[size_t(k0)] : 0, c1 = bandLo_[size_t(k1) + 1];
  std::vector<uint8_t> saved(size_t(width_) * 4);
  int same = 0, other = 0;  // cells with writing in either
  for (int y = std::max(0, from); y < std::min(height_, from + kBeside); ++y) {
    const long long p = start_.pos + y;
    if (!store_->has(p) || !canvas_.readRow(p, saved.data())) continue;
    const uint8_t* was = &start_.pixels[size_t(y) * size_t(width_) * 4];
    for (int k = k0; k <= k1; ++k) {
      if (store_->isDyn(p, k)) continue;
      for (int c = std::max(c0, bandLo_[size_t(k)]); c < std::min(c1, bandLo_[size_t(k) + 1]); ++c) {
        if (store_->level(p, c) < 2) continue;
        bool writing = false, differs = false;
        for (int x = c * P * 4; x < std::min(width_, (c + 1) * P) * 4; ++x) {
          if (x % 4 == 3) continue;
          writing |= std::abs(was[x] - was[c * P * 4 + x % 4]) > 24 || std::abs(saved[size_t(x)] - saved[size_t(c * P * 4 + x % 4)]) > 24;
          differs |= std::abs(was[x] - saved[size_t(x)]) > 24;
        }
        if (writing) ++(differs ? other : same);
      }
    }
  }
  return same > 8 * other;
}

// The rows beside such a bar in the frame the capture started with go under it
// with the first steps. Until the bar was known, its blurred look and its line
// were written over what nothing had proved yet: a row only that frame showed
// clear, the plain inside of a picture. They are written from that frame again,
// but where the line may have been in it, a clear look still replaces that.
void ScrollTracker::restoreStart(int k, int side, const Bar& bar) {
  const long long went = startWent(side);
  const int B = int(bandLo_.size()) - 1, words = store_->words;
  std::vector<uint64_t> blocked, mask(static_cast<size_t>(words)), notClear(static_cast<size_t>(words));
  blockedWords(blocked);
  const long long from = side ? bar.lo + went - kBarLine : bar.lo, to = side ? bar.hi : bar.hi + went + kBarLine;
  for (int y = int(std::max(0LL, from)); y < std::min<long long>(height_, to); ++y) {
    const long long p = start_.pos + y;
    if (p < allowLo_ || p >= allowHi_ || !store_->has(p) || store_->isDyn(p, k)) continue;
    const bool onLine = side ? y >= bar.lo - kBarLine : y < bar.hi + kBarLine;
    const size_t at = size_t(p - store_->origin) * size_t(words);
    const size_t block = size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(words);
    std::fill(mask.begin(), mask.end(), 0);
    // Not the browser's scroll bar, whose handle was elsewhere then.
    for (int c = k ? bandLo_[size_t(k)] : 0;
         c < (k == B - 1 ? cells_ : bandLo_[size_t(k) + 1]) && (c + 3) * opts_.cellPx < width_; ++c)
      mask[size_t(c >> 6)] |= 1ull << (c & 63);
    // Nor what a later frame wrote where it was clear of the bar.
    const uint16_t* wrote = &start_.wrote[size_t(y) * size_t(cells_)];
    for (int w = 0; w < words; ++w)
      for (uint64_t bits = mask[size_t(w)]; bits; bits &= bits - 1) {
        const int row = wrote[size_t(w) * 64 + size_t(std::countr_zero(bits))];
        if (row != Start::kNever && (side ? row < bar.lo - kBarLine : row >= bar.hi + kBarLine)) mask[size_t(w)] ^= bits & -bits;
      }
    uint64_t any = 0;
    for (int w = 0; w < words; ++w) {
      mask[size_t(w)] &= ~(blocked[block + size_t(w)] | (start_.excluded.empty() ? 0 : start_.excluded[block + size_t(w)]));
      any |= mask[size_t(w)];
      // Only this band's values are the ones the image gets, and not the line's.
      notClear[size_t(w)] = onLine ? ~0ull : ~mask[size_t(w)];
      uint64_t& again = store_->again[at + size_t(w)];
      again = onLine ? again | mask[size_t(w)] : again & ~mask[size_t(w)];
    }
    if (!any) continue;
    const uint16_t* bands = &start_.bands[size_t(y) * size_t(B) * 2];
    writeCells(p, &start_.pixels[size_t(y) * size_t(width_) * 4], bands, bands + B, mask.data(), 2, notClear.data());
  }
}

// Whether a page row that changed between two rows of the screen, from <= to,
// did so as it went under such a bar or came out: the band's change ends at the
// bar's edge. One that goes on beyond it is the page's (a video that passes
// under the bar). While it is not sure that it
// is one, a change that fits waits (heldHits_), and the clear text saved before
// stays that long.
ScrollTracker::Veiled ScrollTracker::underVeil(int k, int from, int to) const {
  if (bars_.empty()) return Veiled::No;
  const auto beyond = [](const Veil& v, const Bar& bar, int side) { return side ? v.innerTo < bar.lo : v.innerFrom >= bar.hi; };
  const Bar &top = bars_[size_t(k) * 2], &bottom = bars_[size_t(k) * 2 + 1];
  if ((top.sure && from < top.lo && !beyond(veils_[size_t(k) * 2], top, 0)) ||
      (bottom.sure && to >= bottom.hi && !beyond(veils_[size_t(k) * 2 + 1], bottom, 1)))
    return Veiled::Yes;
  if (from == to) return Veiled::No;
  return (top.hi > 0 && !top.sure && from < top.hi) || (bottom.hi > 0 && !bottom.sure && to >= bottom.lo) ? Veiled::Perhaps
                                                                                                    : Veiled::No;
}

// The cells of a row of the screen that such a bar covers, by words; false for
// none.
bool ScrollTracker::veiledCells(int y, std::vector<uint64_t>& out) const {
  const int B = int(bandLo_.size()) - 1;
  bool any = false;
  for (int k = 0; k < B && !bars_.empty(); ++k) {
    const Bar &top = bars_[size_t(k) * 2], &bottom = bars_[size_t(k) * 2 + 1];
    if (!(top.sure && y < top.hi) && !(bottom.sure && y >= bottom.lo)) continue;
    if (!any) out.assign(size_t(store_->words), 0);
    any = true;
    for (int c = k ? bandLo_[size_t(k)] : 0; c < (k == B - 1 ? cells_ : bandLo_[size_t(k) + 1]); ++c)
      out[size_t(c >> 6)] |= 1ull << (c & 63);
  }
  return any;
}

// A hide-on-scroll-down header returning at the top of the screen over page
// rows already saved clean (#3942): wide disagreement against store_ starting
// near the top edge, staying within the top quarter, with saved agreeing rows
// below it. Returns the row count to hold back (0 for none).
int ScrollTracker::returningTopBarRows(const Signature& cur, long long pos) const {
  if (!hasFrame_ || !store_ || pos <= top_ || pageRows_.empty() || !pageRows_[0]) return 0;
  const int H = cur.h, B = cur.bands, C = cells_, R = opts_.blockRows;
  const int maxH = H / 4;
  if (maxH < R || B < 4 || C <= 0) return 0;
  const unsigned bTol = unsigned(bandTol_), cTol = unsigned(opts_.cellTolerance);
  const auto checkRow = [&](int y, int& elig, int& pinned, int& saved, int& bad, int& leftBad, int& rightBad) {
    elig = pinned = saved = bad = leftBad = rightBad = 0;
    const long long p = pos + y;
    if (!store_->has(p)) return;
    const int brow = std::min(y / R, blockRowCount_ - 1);
    const uint16_t* pin = &bandPinned16_[size_t(brow) * size_t(B)];
    const uint8_t* dyn = store_->dynRow(p);
    const uint16_t* valid = store_->validRow(p);
    const uint16_t* sb = store_->bandRow(p);
    const uint16_t* cb = cur.bandRow(y);
    const uint16_t* cc = cur.cellRow(y);
    const uint32_t* cs = cur.sampleRow(y);
    const size_t pRow = size_t(p - store_->origin) * size_t(C);
    const uint8_t* pVal = &store_->plainVal[pRow];
    const uint32_t* pRgb = &store_->plainRgb[pRow];
    for (int k = 0; k < B; ++k) {
      if (pin[k]) {
        ++pinned;
        continue;
      }
      if (dyn[k]) continue;
      ++elig;
      const int c0 = cur.bandLo[size_t(k)], c1 = cur.bandLo[size_t(k) + 1];
      int sc = 0, plainSaved = 0, plainDiff = 0;
      for (int c = c0; c < c1; ++c) {
        const bool ver = store_->level(p, c) >= 2;
        const bool pl = store_->lead(p, c) >= 2;
        sc += ver || pl;
        if (pl && !ver) {
          ++plainSaved;
          if (absDiff(cc[c], uint16_t(pVal[c] * 64 + 32)) > cTol || !nearRgb(cs[c], pRgb[c], 24)) ++plainDiff;
        }
      }
      if (2 * sc < c1 - c0) continue;
      ++saved;
      const bool bandBad = (valid[k] && absDiff(cb[k], sb[k]) > bTol) || (plainSaved > 0 && 2 * plainDiff >= plainSaved);
      if (bandBad) {
        ++bad;
        if (k * 2 < B) ++leftBad;
        else ++rightBad;
      }
    }
  };
  bool topTrigger = false;
  for (int y = 0; y < std::min(maxH, 24); y += 4) {
    int elig = 0, pinned = 0, saved = 0, bad = 0, lb = 0, rb = 0;
    checkRow(y, elig, pinned, saved, bad, lb, rb);
    if (saved * 2 >= B && bad * 4 >= saved && lb > 0 && rb > 0) {
      topTrigger = true;
      break;
    }
  }
  if (!topTrigger) return 0;
  const int scanEnd = std::min(H, maxH + 48);
  int topBad = 0, strongRows = 0, lastBad = -1, gap = 0;
  for (int y = 0; y < maxH; ++y) {
    int elig = 0, pinned = 0, saved = 0, bad = 0, lb = 0, rb = 0;
    checkRow(y, elig, pinned, saved, bad, lb, rb);
    const bool okSaved = elig >= 4 && saved * 2 >= elig && (saved + pinned) * 2 >= B;
    const bool isStrong = okSaved && bad * 2 >= saved;
    const bool isPart = okSaved && bad * 4 >= saved && lb >= 2 && rb >= 2;
    if (isStrong || isPart) {
      if (y < 24) ++topBad;
      strongRows += isStrong;
      lastBad = y;
      gap = 0;
    } else if (lastBad >= 0) {
      if (++gap > 32) break;
    }
  }
  if (lastBad < 0 || topBad < 2 || strongRows < 2) return 0;
  // Include a narrow trailing edge of the same returning bar (e.g. a taller
  // button or drop shadow on one side of a white header) while contiguous.
  int tailGap = 0;
  for (int y = lastBad + 1; y < maxH; ++y) {
    int elig = 0, pinned = 0, saved = 0, bad = 0, lb = 0, rb = 0;
    checkRow(y, elig, pinned, saved, bad, lb, rb);
    const bool okSaved = elig >= 4 && saved * 2 >= elig && (saved + pinned) * 2 >= B;
    if (okSaved && bad >= 2) {
      lastBad = y;
      tailGap = 0;
    } else if (++tailGap > 4) {
      break;
    }
  }
  int cleanBelow = 0, strongBelow = 0;
  for (int y = lastBad + 1; y < std::min(scanEnd, lastBad + 49); ++y) {
    int elig = 0, pinned = 0, saved = 0, bad = 0, lb = 0, rb = 0;
    checkRow(y, elig, pinned, saved, bad, lb, rb);
    if (elig < 4 || saved * 2 < elig || (saved + pinned) * 2 < B) continue;
    if (bad * 2 >= saved) ++strongBelow;
    else if (bad * 4 <= saved) ++cleanBelow;
  }
  if (cleanBelow < 16 || strongBelow > 0) return 0;
  return std::min(maxH, lastBad + 1);
}

// Records page bands that keep changing between consecutive frames while the
// rest of the frame agrees (#1537: a playing video, an animated banner).
// Returns true when at least one new page band becomes dynamic.
bool ScrollTracker::observeDynamic(const Signature& cur, const Signature& other, long long curPos, long long otherPos,
                                   const std::vector<Candidate>* cands, int pick, bool verifyAgreement) {
  // Two observed changes at a page band mark it dynamic (or one change between
  // other and cur when both already disagree with what store_ saved: three
  // distinct pictures of the same page band).
  constexpr int kDynHits = 2;
  constexpr int kDynTileRows = 3;
  const long long dpLL = curPos - otherPos;
  if (std::llabs(dpLL) >= height_) return false;
  const int dp = int(dpLL);
  const int H = cur.h, B = cur.bands, R = opts_.blockRows;
  const int y0 = std::max(0, -dp), y1 = std::min(H, H - dp);
  if (y1 - y0 < sliverRows(opts_, H)) return false;

  const unsigned bTol = unsigned(bandTol_), cTol = unsigned(opts_.cellTolerance);
  const int tileRows = (H + kTileRows - 1) / kTileRows;
  const size_t tiles = size_t(tileRows) * size_t(B);
  std::vector<uint16_t> tileChanged(tiles, 0), tileAgreed(tiles, 0), tileInf(tiles, 0);
  std::vector<uint16_t> tileCellA(tiles, 0), tileCellI(tiles, 0);
  // Per row and band: 1 where the page changed, 2 where its text agrees.
  std::vector<uint8_t> rowChanged(size_t(H) * size_t(B), 0);
  int agreeRows = 0;

  // At rest (dp == 0) with verifyAgreement: require that the agreeing pixels in
  // the last placed frame were themselves proved to move with the page on that
  // placement (`proofAt_ == frameSerial_`, with `frameSerial_ >= 2`). Checking
  // `!= 0` is not enough because late sticky chrome can appear over screen
  // blocks that showed the page on an earlier step (#1537).
  const int C = cells_;
  // On moving steps (dp != 0), a side column that has never shown page motion
  // while holding interior pinned and wandering blocks (not full-width
  // top/bottom bars, and not a static sidebar) is a fixed changing column such
  // as a sticky slideshow: never mark its page rows dynamic so it cannot paint
  // over already-saved rows (#3658).
  std::vector<uint8_t> skipBand(size_t(B), 0), pinSideBand(size_t(B), 0);
  std::vector<uint8_t> stillBand, wandBand;
  if (dp != 0 && blockRowCount_ > 0) {
    stillBand.assign(size_t(blockRowCount_) * size_t(B), 0);
    wandBand.assign(size_t(blockRowCount_) * size_t(B), 0);
    std::vector<uint8_t> wideBarRow(size_t(blockRowCount_), 0);
    for (int rr = 0; rr < blockRowCount_; ++rr) {
      int pinC = 0;
      for (int c = 0; c < C; ++c) pinC += pinned_[size_t(rr) * size_t(C) + size_t(c)] != 0;
      if (pinC * 3 >= 2 * C) wideBarRow[size_t(rr)] = 1;
    }
    const bool hasStill = !stillNow_.empty();
    const bool hasWand = !wandering_.empty();
    for (int k = 0; k < B; ++k) {
      const int c0 = cur.bandLo[size_t(k)], c1 = cur.bandLo[size_t(k) + 1], bw = c1 - c0;
      int moved = 0, sidePin = 0, sideWand = 0;
      for (int rr = 0; rr < blockRowCount_; ++rr) {
        const size_t rbase = size_t(rr) * size_t(C);
        int stillC = 0;
        bool wandC = false;
        for (int c = c0; c < c1; ++c) {
          const size_t bi = rbase + size_t(c);
          moved += pageMoved_[bi] != 0;
          if (!wideBarRow[size_t(rr)]) {
            sidePin += pinned_[bi] != 0;
            sideWand += wandering_[bi] != 0 || everWandering_[bi] != 0;
          }
          if (hasStill) stillC += stillNow_[bi] != 0;
          if (hasWand && wandering_[bi] != 0) wandC = true;
        }
        if (2 * stillC >= bw) stillBand[size_t(rr) * size_t(B) + size_t(k)] = 1;
        if (wandC) wandBand[size_t(rr) * size_t(B) + size_t(k)] = 1;
      }
      if (sidePin >= bw) pinSideBand[size_t(k)] = 1;
      if (moved <= 1 && sidePin >= 2 * bw && sideWand >= bw) skipBand[size_t(k)] = 1;
    }
  }
  const auto bandAlreadySaved = [&](long long p, int k) {
    if (!store_->has(p)) return false;
    const int c0 = cur.bandLo[size_t(k)], c1 = cur.bandLo[size_t(k) + 1];
    int saved = 0;
    for (int c = c0; c < c1; ++c) saved += store_->level(p, c) >= 2 || store_->lead(p, c) >= 2;
    return 2 * saved >= (c1 - c0);
  };
  bool useProof = false;
  if (dp == 0 && verifyAgreement) {
    if (frameSerial_ < 2) return false;
    for (uint32_t at : proofAt_)
      if (at == frameSerial_) {
        useProof = true;
        break;
      }
    if (!useProof) return false;
  }
  const auto bandInPageArea = [&](int brow, int k) {
    if (!useProof) return true;
    const uint32_t* pr = &proofAt_[size_t(brow) * size_t(C)];
    for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c)
      if (pr[c] == frameSerial_) return true;
    return false;
  };

  auto otherLayerTile = [&](size_t t) {
    if (!cands) return false;
    for (size_t i = 0; i < cands->size(); ++i) {
      if (int(i) == pick || !(*cands)[i].accepted) continue;
      if (t < (*cands)[i].moving.size() && (*cands)[i].moving[t] == 1) return true;
    }
    return false;
  };

  for (int y = y0; y < y1; ++y) {
    const int yo = y + dp;
    const long long p = curPos + y;
    const int brow = std::min(y / R, blockRowCount_ - 1);
    const int boref = std::min(yo / R, blockRowCount_ - 1);
    const uint16_t* pa = &bandPinned16_[size_t(brow) * B];
    const uint16_t* pb = &bandPinned16_[size_t(boref) * B];
    const uint16_t* ba = cur.bandRow(y);
    const uint16_t* bb = other.bandRow(yo);
    const uint16_t* bs = other.bandRow(y);
    const uint16_t* ta = cur.bandTexRow(y);
    const uint16_t* tb = other.bandTexRow(yo);
    const uint16_t* ca = cur.cellRow(y);
    const uint16_t* cb = other.cellRow(yo);
    const uint16_t* cta = cur.cellTexRow(y);
    const uint16_t* ctb = other.cellTexRow(yo);
    const size_t tileBase = size_t(y / kTileRows) * size_t(B);
    const uint8_t* sd = store_->has(p) ? store_->dynRow(p) : nullptr;
    int rowAg = 0;
    for (int k = 0; k < B; ++k) {
      if (pa[k] || pb[k] || skipBand[size_t(k)] || (sd && sd[k])) continue;
      const bool tex = (ta[k] | tb[k]) != 0;
      const bool bandOk = absDiff(ba[k], bb[k]) <= bTol;
      if (!tex && bandOk) continue;
      if (dp != 0 && absDiff(ba[k], bs[k]) <= bTol) continue;
      if (!stillBand.empty() &&
          (stillBand[size_t(brow) * size_t(B) + size_t(k)] || stillBand[size_t(boref) * size_t(B) + size_t(k)]) &&
          bandAlreadySaved(p, k))
        continue;
      const size_t t = tileBase + size_t(k);
      if (tex && bandOk && !verifyAgreement) {
        ++tileInf[t];
        ++tileAgreed[t];
        ++rowAg;
        rowChanged[size_t(y) * size_t(B) + size_t(k)] = 2;
        continue;
      }
      unsigned cellA = 0, cellI = 0, allC = 0, allDiff = 0;
      for (int c = cur.bandLo[size_t(k)]; c < cur.bandLo[size_t(k) + 1]; ++c) {
        const bool ok = absDiff(ca[c], cb[c]) <= cTol;
        ++allC;
        allDiff += !ok;
        if (!(cta[c] | ctb[c])) continue;
        ++cellI;
        cellA += ok;
      }
      if (tex) {
        ++tileInf[t];
        tileCellA[t] = uint16_t(tileCellA[t] + cellA);
        tileCellI[t] = uint16_t(tileCellI[t] + cellI);
      }
      const bool cellsChanged = (cellI > 0 && 2 * (cellI - cellA) >= cellI) || (allC > 0 && 2 * allDiff >= allC);
      if (tex && bandOk && !cellsChanged) {
        if (bandInPageArea(brow, k)) {
          ++tileAgreed[t];
          ++rowAg;
          rowChanged[size_t(y) * size_t(B) + size_t(k)] = 2;
        }
      } else if ((!bandOk || (verifyAgreement && tex)) && cellsChanged) {
        ++tileChanged[t];
        rowChanged[size_t(y) * size_t(B) + size_t(k)] = 1;
      }
    }
    agreeRows += rowAg >= 2;
  }

  bool allowFastStoreDiff = true;
  if (verifyAgreement) {
    int agreedTiles = 0, shownTiles = 0;
    unsigned ka = 0, ki = 0, caSum = 0, ciSum = 0;
    for (size_t t = 0; t < tiles; ++t) {
      if (tileInf[t] < 2 && tileChanged[t] < kDynTileRows) continue;
      ++shownTiles;
      if (tileInf[t] >= 2 && 2 * tileAgreed[t] >= tileInf[t]) {
        ++agreedTiles;
        ka += tileAgreed[t];
        ki += tileInf[t];
        caSum += tileCellA[t];
        ciSum += tileCellI[t];
      }
    }
    if (agreeRows < opts_.minEvidenceRows || shownTiles == 0) return false;
    const double area = double(agreedTiles) / shownTiles;
    const double bandsKept = ki ? double(ka) / ki : 0.0;
    const double cellsKept = ciSum ? double(caSum) / ciSum : 0.0;
    const double minCells = dp == 0 ? opts_.recoverCells : 0.80;
    // A full-card playing video (Shorts / TikTok / Reels) can cover 80-90% of
    // the moving viewport while its static captions, borders and UI agree
    // strongly across consecutive frames (#2510).
    const double minArea =
        (bandsKept >= 0.90 && cellsKept >= (dp == 0 ? opts_.recoverCells : 0.85))
            ? std::min(opts_.minArea, dp == 0 ? 0.08 : 0.10)
            : opts_.minArea;
    if (area < minArea || bandsKept < opts_.acceptBands || cellsKept < minCells) return false;
    allowFastStoreDiff = area >= opts_.minArea;
  }

  watchVeils(rowChanged, curPos, dp);
  const int retTop = std::max(returningTopBarRows(cur, curPos), returningTopBarRows(other, otherPos));
  bool anyMarked = false;
  std::vector<uint8_t> hitDone(size_t(H) * size_t(B), 0);
  const auto count = [&](long long p, int k, int step) {
    if (!store_->has(p) || store_->isDyn(p, k)) return;
    uint8_t& hits = store_->dynHitsRow(p)[k];
    hits = uint8_t(std::min(255, int(hits) + step));
    if (hits >= kDynHits) anyMarked |= store_->markDyn(p, k);
  };
  const auto recordHit = [&](int y, int k) {
    const size_t idx = size_t(y) * size_t(B) + size_t(k);
    if (hitDone[idx] || rowChanged[idx] != 1) return;
    hitDone[idx] = 1;
    const long long p = curPos + y;
    if (!store_->has(p) || store_->isDyn(p, k)) return;
    if (retTop > 0 && std::min(y, y + dp) < retTop && bandAlreadySaved(p, k)) return;
    const Veiled veiled = underVeil(k, std::min(y, y + dp), std::max(y, y + dp));
    if (veiled == Veiled::Yes && bandAlreadySaved(p, k)) return;
    const int brow = std::min(y / R, blockRowCount_ - 1);
    const int boref = std::min((y + dp) / R, blockRowCount_ - 1);
    const bool wandHere = !wandBand.empty() && pinSideBand[size_t(k)] &&
                          (wandBand[size_t(brow) * size_t(B) + size_t(k)] ||
                           wandBand[size_t(boref) * size_t(B) + size_t(k)]);
    const bool storeDiff = allowFastStoreDiff && !wandHere && store_->validRow(p)[k] &&
                           absDiff(cur.bandRow(y)[k], store_->bandRow(p)[k]) > bTol &&
                           absDiff(other.bandRow(y + dp)[k], store_->bandRow(p)[k]) > bTol;
    const int step = storeDiff ? kDynHits : 1;
    if (veiled == Veiled::Perhaps && bandAlreadySaved(p, k)) {
      const Bar& top = bars_[size_t(k) * 2];
      heldHits_[{p, k, !(top.hi > 0 && !top.sure && std::min(y, y + dp) < top.hi)}] += step;
      return;
    }
    count(p, k, step);
  };
  // What waited until a bar was told from the page.
  std::erase_if(heldHits_, [&](const auto& held) {
    const auto& [p, k, atFoot] = held.first;
    const Bar& bar = bars_[size_t(k) * 2 + size_t(atFoot)];
    if (p < curPos - H || p >= curPos + 2 * H) return true;
    if (bar.hi > 0) return bar.sure;
    count(p, k, held.second);
    return true;
  });
  for (int tr = y0 / kTileRows; tr <= (y1 - 1) / kTileRows; ++tr) {
    const int rStart = std::max(y0, tr * kTileRows);
    const int rEnd = std::min(y1, (tr + 1) * kTileRows);
    for (int k = 0; k < B; ++k) {
      const size_t t = size_t(tr) * size_t(B) + size_t(k);
      if (tileChanged[t] < kDynTileRows || tileChanged[t] <= tileAgreed[t] || otherLayerTile(t)) continue;
      for (int y = rStart; y < rEnd; ++y)
        if (rowChanged[size_t(y) * size_t(B) + size_t(k)] == 1) recordHit(y, k);
      // Extend across the tile boundary while contiguous changed rows belong
      // to the same video whose top/bottom edge falls mid-tile (#1537).
      for (int y = rStart - 1; y >= std::max(y0, rStart - kTileRows); --y) {
        if (rowChanged[size_t(y) * size_t(B) + size_t(k)] != 1) break;
        if (otherLayerTile(size_t(y / kTileRows) * size_t(B) + size_t(k))) break;
        recordHit(y, k);
      }
      for (int y = rEnd; y < std::min(y1, rEnd + kTileRows); ++y) {
        if (rowChanged[size_t(y) * size_t(B) + size_t(k)] != 1) break;
        if (otherLayerTile(size_t(y / kTileRows) * size_t(B) + size_t(k))) break;
        recordHit(y, k);
      }
    }
  }
  hasDyn_ |= anyMarked;
  return anyMarked;
}

// Writes each dynamic page region (a playing video, an animated banner) from
// a single placed frame so its pixels are never mixed across frames (#1537).
// When a placed frame shows strictly more unblocked rows of a dynamic region
// than any earlier snapshot, it replaces the region's pixels cleanly; when a
// dynamic region is taller than the viewport, later frames only fill rows not
// yet written.
void ScrollTracker::snapshotDynamic(const FrameView& frame, long long pos, const Signature& cur, const Signature& ref,
                                    int d) {
  if (!hasDyn_ || !store_) return;
  const int H = height_, B = int(bandLo_.size()) - 1, P = opts_.cellPx;
  const int words = store_->words;
  const long long winLo = std::max({allowLo_, top_, pos - H});
  const long long winHi = std::min({allowHi_, bottom_, pos + 2LL * H});
  if (winHi <= winLo) return;
  const int nRows = int(winHi - winLo);
  // Close small vertical gaps (<= 16 rows) within a dynamic band so a single
  // momentarily matching row inside a video stays part of the same component.
  for (int k = 0; k < B; ++k) {
    int lastDyn = -1;
    for (int r = 0; r < nRows; ++r) {
      const long long p = winLo + r;
      if (!store_->has(p) || !store_->isDyn(p, k)) continue;
      if (lastDyn >= 0 && r - lastDyn > 1 && r - lastDyn - 1 <= 16)
        for (int g = lastDyn + 1; g < r; ++g) store_->markDyn(winLo + g, k);
      lastDyn = r;
    }
  }
  std::vector<uint8_t> seen(size_t(nRows) * size_t(B), 0);
  std::vector<std::pair<int, int>> stack;
  std::vector<uint64_t> blocked;
  std::vector<uint64_t> area;
  bool haveBlocked = false;
  bool haveArea = false;
  int pageRow0 = 0, pageRow1 = blockRowCount_ - 1;
  while (pageRow0 < blockRowCount_ && !pageRows_[size_t(pageRow0)]) ++pageRow0;
  while (pageRow1 >= 0 && !pageRows_[size_t(pageRow1)]) --pageRow1;
  const bool havePageBand = pageRow0 <= pageRow1;
  for (int r0 = 0; r0 < nRows; ++r0) {
    const long long pr0 = winLo + r0;
    if (!store_->has(pr0)) continue;
    for (int k0 = 0; k0 < B; ++k0) {
      const size_t idx0 = size_t(r0) * size_t(B) + size_t(k0);
      if (seen[idx0] || !store_->isDyn(pr0, k0)) continue;
      int minR = r0, maxR = r0, minK = k0, maxK = k0;
      seen[idx0] = 1;
      stack.clear();
      stack.push_back({r0, k0});
      while (!stack.empty()) {
        const auto [r, k] = stack.back();
        stack.pop_back();
        minR = std::min(minR, r);
        maxR = std::max(maxR, r);
        minK = std::min(minK, k);
        maxK = std::max(maxK, k);
        const int nb[4][2] = {{r - 1, k}, {r + 1, k}, {r, k - 1}, {r, k + 1}};
        for (const auto& q : nb) {
          if (q[0] < 0 || q[0] >= nRows || q[1] < 0 || q[1] >= B) continue;
          const size_t ni = size_t(q[0]) * size_t(B) + size_t(q[1]);
          if (seen[ni]) continue;
          const long long np = winLo + q[0];
          if (!store_->has(np) || !store_->isDyn(np, q[1])) continue;
          seen[ni] = 1;
          stack.push_back({q[0], q[1]});
        }
      }
      const long long p0 = winLo + minR, p1 = winLo + maxR + 1;
      const long long c0 = std::max({p0, pos, allowLo_}), c1 = std::min({p1, pos + H, allowHi_});
      if (c1 <= c0) continue;
      if (!haveBlocked) {
        blockedWords(blocked);
        pageArea(area);
        for (uint64_t w : area)
          if (w) {
            haveArea = true;
            break;
          }
        haveBlocked = true;
      }
      const int C = cells_;
      const auto chromeBlocked = [&](int brow, int c) {
        if (!havePageBand) return false;
        if (brow < pageRow0 || brow > pageRow1) return true;
        if ((pageRow0 > 0 && brow == pageRow0) || (pageRow1 < blockRowCount_ - 1 && brow == pageRow1)) {
          if (haveArea && !((area[size_t(brow) * size_t(words) + size_t(c >> 6)] >> (c & 63)) & 1ull)) return true;
        }
        return false;
      };
      const int bandColLo = bandLo_[size_t(minK)], bandColHi = bandLo_[size_t(maxK + 1)];
      const int writeLo = minK == 0 ? 0 : bandColLo;
      const int writeHi = maxK == B - 1 ? C : bandColHi;
      // Score each candidate frame by the exact number of unblocked cells it
      // can write across [writeLo, writeHi) over the confirmed dynamic rows
      // [p0, p1), so clearing an exclusion in an outer margin or widening the
      // dynamic region replaces an earlier partial snapshot without letting a
      // permanently pinned scrollbar zero out the score (#1537).
      const int retBr = returningTopRows_ > 0
                            ? std::min(blockRowCount_, (returningTopRows_ + opts_.blockRows - 1) / opts_.blockRows)
                            : 0;
      long long frameCovered = 0;
      for (long long p = c0; p < c1; ++p) {
        const int y = int(p - pos);
        const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
        if (brow < retBr) continue;
        const uint64_t* blk = &blocked[size_t(brow) * size_t(words)];
        for (int c = writeLo; c < writeHi; ++c)
          if (!((blk[c >> 6] >> (c & 63)) & 1ull) && !chromeBlocked(brow, c)) ++frameCovered;
      }
      // Also consider the retained topmost (`topCopy_`) and bottommost
      // (`bottomCopy_`) frames over the confirmed dynamic rows [p0, p1) so a
      // video that started leaving the top or bottom of the viewport before
      // being marked dynamic is still written cleanly from one frame (#1537).
      const auto scoreCopy = [&](const FrameCopy& copy, long long r0, long long r1) {
        long long cov = 0;
        for (long long p = r0; p < r1; ++p) {
          const int y = int(p - copy.pos);
          const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
          for (int c = writeLo; c < writeHi; ++c) {
            const size_t bi = size_t(brow) * size_t(C) + size_t(c);
            if (copy.tag[bi] == copy.serial && !closed_[bi] && !excl_[bi] && !ghost_[bi] && !chromeBlocked(brow, c)) ++cov;
          }
        }
        return cov;
      };
      long long topCovered = 0, botCovered = 0;
      long long tc0 = 0, tc1 = 0, bc0 = 0, bc1 = 0;
      if (!topCopy_.tag.empty() && topCopy_.pos < pos) {
        tc0 = std::max({p0, topCopy_.pos, allowLo_});
        tc1 = std::min({p1, topCopy_.pos + H, allowHi_});
        if (tc1 > tc0) topCovered = scoreCopy(topCopy_, tc0, tc1);
      }
      if (!bottomCopy_.tag.empty() && bottomCopy_.pos > pos) {
        bc0 = std::max({p0, bottomCopy_.pos, allowLo_});
        bc1 = std::min({p1, bottomCopy_.pos + H, allowHi_});
        if (bc1 > bc0) botCovered = scoreCopy(bottomCopy_, bc0, bc1);
      }
      const FrameCopy* chosenCopy = nullptr;
      long long unblockedCells = frameCovered;
      long long w0 = c0, w1 = c1;
      if (topCovered > 0 && topCovered >= unblockedCells) {
        chosenCopy = &topCopy_;
        unblockedCells = topCovered;
        w0 = tc0;
        w1 = tc1;
      }
      if (botCovered > 0 && botCovered >= unblockedCells && (!chosenCopy || botCovered > unblockedCells)) {
        chosenCopy = &bottomCopy_;
        unblockedCells = botCovered;
        w0 = bc0;
        w1 = bc1;
      }
      if (unblockedCells <= 0) continue;
      long long prevBest = 0;
      DynSnap* prevSnap = nullptr;
      for (DynSnap& s : dynSnaps_)
        if (s.p0 < p1 && s.p1 > p0 && s.k0 <= maxK && s.k1 >= minK) {
          if (s.coveredCells > prevBest) {
            prevBest = s.coveredCells;
            prevSnap = &s;
          }
        }
      bool replace = unblockedCells > prevBest;
      // If a transient change (e.g. a lazy-loaded image fading in or a hover
      // popup dismissing) stops changing across 2 consecutive placed frames at
      // full coverage and differs from the saved snapshot, replace the saved
      // snapshot with the newly settled frame (#1537).
      if (!replace && prevSnap && !prevSnap->bands.empty() && d != 0 && frameCovered == prevBest && frameCovered > 0) {
        const int bTol = bandTol_;
        const int prevW = prevSnap->k1 - prevSnap->k0 + 1;
        int agreed = 0, total = 0, snapAgreed = 0, snapTotal = 0;
        for (long long p = c0; p < c1; ++p) {
          const int y = int(p - pos);
          const int oy = y + d;
          if (oy < 0 || oy >= H) continue;
          const uint16_t* ba = cur.bandRow(y);
          const uint16_t* bb = ref.bandRow(oy);
          const uint16_t* sb = (p >= prevSnap->p0 && p < prevSnap->p1)
                                   ? &prevSnap->bands[size_t(p - prevSnap->p0) * size_t(prevW)]
                                   : nullptr;
          for (int k = minK; k <= maxK; ++k) {
            ++total;
            if (absDiff(ba[k], bb[k]) <= unsigned(bTol)) ++agreed;
            if (sb && k >= prevSnap->k0 && k <= prevSnap->k1) {
              ++snapTotal;
              if (absDiff(ba[k], sb[k - prevSnap->k0]) <= unsigned(bTol)) ++snapAgreed;
            }
          }
        }
        const bool stable = total >= 8 && agreed * 100 >= total * 95;
        const bool differsFromSnap = snapTotal >= 8 && snapAgreed * 100 < snapTotal * 95;
        if (stable && differsFromSnap) {
          prevSnap->settledCount = uint8_t(std::min(255, int(prevSnap->settledCount) + 1));
          if (prevSnap->settledCount >= 2) {
            chosenCopy = nullptr;
            w0 = c0;
            w1 = c1;
            unblockedCells = frameCovered;
            replace = true;
          }
        } else {
          prevSnap->settledCount = 0;
        }
      }
      // When replacing from a retained copy (`topCopy_` / `bottomCopy_`), also
      // include contiguous boundary rows just outside [p0, p1) that were
      // already observed changing (`dynHits >= 1` across at least half the
      // dynamic bands) before scrolling off the viewport edge, stopping at any
      // static or zero-hit row and never locking them as verified (#1537).
      long long extW0 = w0, extW1 = w1;
      if (replace && chosenCopy) {
        const auto rowIsStatic = [&](long long p) {
          if (!store_->has(p)) return true;
          const size_t at = size_t(p - store_->origin) * size_t(words);
          const uint8_t* votes = &store_->plainVotes[size_t(p - store_->origin) * size_t(C)];
          int verCells = 0, plainConfirmed = 0;
          for (int c = bandColLo; c < bandColHi; ++c) {
            if ((store_->ver[at + size_t(c >> 6)] >> (c & 63)) & 1ull) ++verCells;
            if ((votes[c] & 0x7F) >= 2) ++plainConfirmed;
          }
          return verCells * 4 >= (bandColHi - bandColLo) || plainConfirmed * 2 >= (bandColHi - bandColLo);
        };
        const auto rowDynHits = [&](long long p) {
          const uint8_t* dh = store_->dynHitsRow(p);
          int hitBands = 0;
          for (int k = minK; k <= maxK; ++k) hitBands += dh[k] > 0;
          return hitBands;
        };
        if (chosenCopy == &topCopy_ && p0 <= pos + 8 && w0 > topCopy_.pos) {
          const long long limit = std::max({topCopy_.pos, allowLo_, p0 - 64});
          for (long long p = w0 - 1; p >= limit && !rowIsStatic(p); --p) {
            const int hits = rowDynHits(p);
            if (hits == 0) break;
            if (hits * 2 >= (maxK - minK + 1)) extW0 = p;
          }
        } else if (chosenCopy == &bottomCopy_ && p1 >= pos + H - 8 && w1 < bottomCopy_.pos + H) {
          const long long limit = std::min({bottomCopy_.pos + H, allowHi_, p1 + 64});
          for (long long p = w1; p < limit && !rowIsStatic(p); ++p) {
            const int hits = rowDynHits(p);
            if (hits == 0) break;
            if (hits * 2 >= (maxK - minK + 1)) extW1 = p + 1;
          }
        }
      }
      const long long srcPos = chosenCopy ? chosenCopy->pos : pos;
      for (long long p = extW0; p < extW1; ++p) {
        if (!store_->has(p)) continue;
        const bool confirmedRow = p >= p0 && p < p1;
        const int y = int(p - srcPos);
        const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
        const uint64_t* blk = &blocked[size_t(brow) * size_t(words)];
        const size_t at = size_t(p - store_->origin) * size_t(words);
        const uint8_t* row = chosenCopy ? &chosenCopy->px[size_t(y) * size_t(width_) * 4] : frame.row(y);
        int spanStart = -1;
        const auto flushSpan = [&](int endC) {
          if (spanStart < 0) return;
          const int x0 = spanStart * P, x1 = std::min(width_, endC * P);
          canvas_.writeSpan(p, x0, x1, row + size_t(x0) * 4);
          spanStart = -1;
        };
        for (int c = writeLo; c < writeHi; ++c) {
          const int w = c >> 6;
          const uint64_t bit = 1ull << (c & 63);
          const size_t bi = size_t(brow) * size_t(C) + size_t(c);
          const bool cellBlocked =
              chromeBlocked(brow, c) ||
              (chosenCopy ? (chosenCopy->tag[bi] != chosenCopy->serial || closed_[bi] || excl_[bi] || ghost_[bi])
                          : (brow < retBr || (blk[w] & bit) != 0));
          const bool skip = cellBlocked || (!replace && (store_->prov[at + size_t(w)] & bit) != 0);
          if (skip) {
            flushSpan(c);
            continue;
          }
          store_->prov[at + size_t(w)] |= bit;
          if (confirmedRow)
            store_->ver[at + size_t(w)] |= bit;
          else
            store_->ver[at + size_t(w)] &= ~bit;
          if (spanStart < 0) spanStart = c;
        }
        flushSpan(writeHi);
      }
      if (replace) {
        std::vector<uint16_t> snapBands;
        const bool haveCopyBands = chosenCopy && chosenCopy->bands.size() == size_t(H) * size_t(B);
        if ((!chosenCopy || haveCopyBands) && w1 > w0) {
          const int bandW = maxK - minK + 1;
          snapBands.resize(size_t(w1 - w0) * size_t(bandW));
          for (long long p = w0; p < w1; ++p) {
            const int y = int(p - srcPos);
            const uint16_t* ba = chosenCopy ? &chosenCopy->bands[size_t(y) * size_t(B)] : cur.bandRow(y);
            std::memcpy(&snapBands[size_t(p - w0) * size_t(bandW)], ba + minK, size_t(bandW) * sizeof(uint16_t));
          }
        }
        std::erase_if(dynSnaps_, [&](const DynSnap& s) {
          return s.p0 < p1 && s.p1 > p0 && s.k0 <= maxK && s.k1 >= minK;
        });
        dynSnaps_.push_back({w0, w1, minK, maxK, unblockedCells, 0, std::move(snapBands)});
      }
    }
  }
}

// Looks the frame up in the image already built, at the positions [lo, hi]
// that keep more than a sliver of overlap with the extent (peaks nearest the
// expected one first), by bands against the store, then cells against the
// canvas.
std::vector<ScrollTracker::Candidate> ScrollTracker::searchStore(const Signature& cur, long long expectedPos, long long lo,
                                                                 long long hi, size_t maxPeaks) const {
  std::vector<Candidate> out;
  const int H = cur.h;
  const int sliver = sliverRows(opts_, H);
  lo = std::max(lo, top_ - H + sliver);
  hi = std::min(hi, bottom_ - sliver);
  if (hi < lo) return out;
  const double floor = opts_.coarseFloor;
  const long long n = hi - lo + 1;
  std::vector<float> coarse(size_t(n), 0.f);
  for (long long pos = lo; pos <= hi; ++pos) coarse[size_t(pos - lo)] = float(storeCoarseShare(cur, pos, floor));
  std::vector<long long> peaks;
  for (int i : pickPeaks(coarse, floor, std::clamp(expectedPos, lo, hi) - lo)) peaks.push_back(lo + i);
  if (peaks.size() > maxPeaks) peaks.resize(maxPeaks);
  Tally t, tc;
  std::vector<uint16_t> sigs;
  std::vector<uint8_t> have;
  for (long long p : peaks) {
    // The best of the peak's neighbours by bands on every second row, then
    // the best of that one's by cells.
    long long bestPos = p;
    double bestBands = -1;
    for (long long pos = std::max(lo, p - 3); pos <= std::min(hi, p + 3); ++pos) {
      storeBandTally(cur, pos, 2, t);
      if (t.share() > bestBands) {
        bestBands = t.share();
        bestPos = pos;
      }
    }
    Candidate best;
    best.cells = -1;
    storeCellSigs(bestPos - 1, H + 2, sigs, have);
    for (long long pos = bestPos - 1; pos <= bestPos + 1; ++pos) {
      storeCellTally(cur, pos, sigs, have, bestPos - 1, tc);
      if (tc.share() <= best.cells) continue;
      storeBandTally(cur, pos, 1, t);
      Candidate c;
      c.d = int(pos - lastPos_);
      judge(c, t, tc, int(std::clamp<long long>(top_ - pos, 0, H)), int(std::clamp<long long>(bottom_ - pos, 0, H)));
      best = c;
    }
    if (best.cells < 0) continue;
    bool dup = false;
    for (const Candidate& o : out) dup |= o.d == best.d;
    if (!dup) out.push_back(best);
  }
  return out;
}

namespace {
// A block of the screen is the page's area for this many placed frames after
// a pair showed the page in it (the page's last rows, seen in the last frame
// only, are written where the frames before showed the page).
constexpr uint32_t kAreaFrames = 8;
}  // namespace

// The pinned mask learns from a step that moved: per block, cells that
// stayed where they were while textured (and are not where the page moved
// them) vote for "stayed", cells that are where the page moved them and not
// where they were vote for "moved".
void ScrollTracker::learn(const Signature& cur, const Signature& ref, int d) {
  const int H = cur.h, C = cur.cells, R = opts_.blockRows;
  if (std::abs(d) < opts_.learnMinStep) {
    // Too small a step to learn from: what the last step held back stays held
    // back (a banner's flat inside does not become the page between steps).
    return;
  }
  std::fill(stillNow_.begin(), stillNow_.end(), 0);
  ++learnedSteps_;
  using Votes = std::vector<uint16_t>;
  const size_t blocks = size_t(blockRowCount_) * C;
  Votes stay(blocks, 0), stayFlat(blocks, 0), move(blocks, 0), astray(blocks, 0);
  const unsigned tol = unsigned(opts_.cellTolerance);
  // After a step over half the page's height, the page's middle rows land only
  // on what lies above and under the page (a tool bar, a status bar), which
  // looks different either way: letters that met the same letter there would
  // count as standing still, a whole column of them where every line has the
  // same word (#3263). Their votes are counted apart.
  std::vector<uint8_t> beyond;
  strictRows(beyond, nullptr, nullptr);
  const auto onPage = [&](int y) { return y >= 0 && y < H && !beyond[size_t(std::min(y / R, blockRowCount_ - 1))]; };
  std::array<Votes, 4> apart;
  const unsigned bgCellStart = pageSwitched_ ? activeBgCell_ : pageCell_;
  for (int y = 0; y < H; ++y) {
    const bool fwd = y + d >= 0 && y + d < H, back = y - d >= 0 && y - d < H;
    // Where neither frame shows where the page moved this row, a cell that
    // looks the same at the same place is a coincidence, not evidence.
    if (!fwd && !back) continue;
    const bool middle = onPage(y) && !onPage(y + d) && !onPage(y - d);
    if (middle && apart[0].empty()) apart.fill(Votes(blocks, 0));
    const size_t base = size_t(std::min(y / R, blockRowCount_ - 1)) * C;
    const auto exclAt = [&](int yy) { return &exclLane16_[size_t(std::min(yy / R, blockRowCount_ - 1)) * C]; };
    votes(cur.cellRow(y), ref.cellRow(y), cur.cellTexRow(y), ref.cellTexRow(y), fwd ? ref.cellRow(y + d) : nullptr,
          back ? cur.cellRow(y - d) : nullptr, fwd ? exclAt(y + d) : nullptr, back ? exclAt(y - d) : nullptr, C, tol, tol / 8,
          bgCellStart, &(middle ? apart[0] : stay)[base], &(middle ? apart[1] : stayFlat)[base],
          &(middle ? apart[2] : move)[base], &(middle ? apart[3] : astray)[base]);
  }
  // They count in the columns whose other rows do not show text moving with
  // the page: there something may stand still in those rows only.
  if (!apart[0].empty()) {
    std::vector<int> moved(size_t(C), 0);
    for (int y = 0; y < H; ++y) {
      if (!onPage(y) || !onPage(y + d)) continue;
      const uint16_t *a = cur.cellRow(y), *b = ref.cellRow(y + d), *tex = cur.cellTexRow(y);
      for (int c = 0; c < C; ++c) moved[size_t(c)] += tex[c] && absDiff(a[c], b[c]) <= tol;
    }
    for (size_t i = 0; i < blocks; ++i)
      if (!beyond[i / size_t(C)]) moved[i % size_t(C)] -= stay[i];
    const std::array<Votes*, 4> all{&stay, &stayFlat, &move, &astray};
    for (size_t i = 0; i < blocks; ++i)
      for (size_t k = 0; k < all.size() && moved[i % size_t(C)] <= 0; ++k) (*all[k])[i] += apart[k][i];
  }
  bool changed = false;
  // Record textured page motion first so this step's moving text also
  // establishes confirmed page columns immediately (#1537). Requiring `move`
  // to dominate both staying and astray rows prevents random coincidences in
  // an animated sticky ad from counting as scrolling page motion.
  for (size_t i = 0; i < stay.size(); ++i) {
    if (excl_[i] || ghost_[i]) continue;
    const unsigned all = stay[i] + stayFlat[i];
    if (move[i] >= 3 && move[i] >= 3 * (all + astray[i])) pageMoved_[i] = 1;
  }
  auto isWand = [&](size_t idx) {
    return !excl_[idx] && !ghost_[idx] && !pinned_[idx] && !closed_[idx] &&
           (wandering_[idx] > 0 || (astray[idx] >= 1 && move[idx] == 0 && stay[idx] < astray[idx]));
  };
  // Confirmed page membership carried across changing in-page videos (#1537):
  // down each column, any segment between pinned/excluded/loose parts that has
  // at least two non-wandering blocks with textured motion (`pageMoved_`)
  // belongs to the scrolling page. Transient `stillNow_` does not split the
  // segment, and membership does not expire after kAreaFrames while scrolling
  // back and forth.
  std::vector<uint8_t> confirmedPage(stay.size(), 0);
  std::vector<uint8_t> boxedByPinned(stay.size(), 0);
  for (int c = 0; c < C; ++c)
    for (int r = 0; r < blockRowCount_;) {
      const auto stuck = [&](int rr) {
        const size_t idx = size_t(rr) * C + c;
        return pinned_[idx] || closed_[idx] || ghost_[idx] || excl_[idx];
      };
      if (stuck(r)) {
        ++r;
        continue;
      }
      int e = r;
      int movedBlocks = 0;
      bool anyMoved = false;
      for (; e < blockRowCount_ && !stuck(e); ++e) {
        const size_t idx = size_t(e) * C + c;
        if (pageMoved_[idx] != 0) anyMoved = true;
        movedBlocks += pageMoved_[idx] != 0 && !isWand(idx);
      }
      if (!anyMoved && r > 0 && pinned_[size_t(r - 1) * C + c] && e < blockRowCount_ && pinned_[size_t(e) * C + c])
        for (int k = r; k < e; ++k) boxedByPinned[size_t(k) * C + c] = 1;
      if (movedBlocks >= 2)
        for (int k = r; k < e; ++k) confirmedPage[size_t(k) * C + c] = 1;
      r = e;
    }
  // Detect fixed/floating animated overlays sitting over the moving page:
  // an in-page video's boundary can only remain at the same viewport block
  // row while the page stays within ~2 block rows of where that boundary first
  // appeared there, whereas a viewport-fixed animated player or bottom ad
  // keeps the same boundary block row beside cleanly moving text (even across
  // plain padding blocks) across >= 3 block rows of net page movement (#1537).
  const auto hasMovingAcrossPlain = [&](int br0, int c, int dir) {
    constexpr int kMaxPlainPadBlocks = 6;
    for (int step = 1; step <= kMaxPlainPadBlocks; ++step) {
      const int nbr = br0 + dir * step;
      if (nbr < 0 || nbr >= blockRowCount_) return false;
      const size_t ni = size_t(nbr) * C + size_t(c);
      if (pinned_[ni] || closed_[ni] || ghost_[ni] || excl_[ni]) return false;
      if (astray[ni] != 0) return false;
      if (move[ni] >= 3) return true;
      if (stay[ni] != 0) return false;
    }
    return false;
  };
  const long long newPos = lastPos_ + d;
  for (size_t i = 0; i < stay.size(); ++i) {
    if (excl_[i] || ghost_[i]) {
      wanderingEdge_[i] = 0;
      wanderingEdgePos_[i] = 0;
      continue;
    }
    const unsigned s = stay[i], m = move[i], x = astray[i];
    if (x >= 3 && m == 0 && s < x) {
      const int br = int(i) / C, c = int(i) % C;
      if (hasMovingAcrossPlain(br, c, -1) || hasMovingAcrossPlain(br, c, 1)) {
        if (wanderingEdge_[i] == 0) wanderingEdgePos_[i] = lastPos_;
        wanderingEdge_[i] = uint8_t(std::min(255, int(wanderingEdge_[i]) + 1));
      } else {
        wanderingEdge_[i] = 0;
        wanderingEdgePos_[i] = 0;
      }
    } else if (m >= 3 || x == 0) {
      wanderingEdge_[i] = 0;
      wanderingEdgePos_[i] = 0;
    }
  }
  // Mark any 4-connected wandering component with >= 2 stationary-edge blocks
  // whose edge stayed fixed across >= 3 block rows of page travel as a fixed
  // overlay so it does not inherit scrolling-page membership.
  std::vector<uint8_t> fixedOverlay(stay.size(), 0);
  std::vector<uint8_t> compactWand(stay.size(), 0);
  {
    const long long minFixedTravel = 3LL * opts_.blockRows;
    std::vector<uint8_t> seenW(stay.size(), 0);
    std::vector<size_t> comp;
    for (size_t start = 0; start < stay.size(); ++start) {
      if (seenW[start] || !isWand(start)) continue;
      seenW[start] = 1;
      comp.clear();
      comp.push_back(start);
      int fixedEdges = 0;
      int minBr = int(start) / C, maxBr = minBr;
      for (size_t head = 0; head < comp.size(); ++head) {
        const size_t curI = comp[head];
        fixedEdges += wanderingEdge_[curI] >= 2 && std::llabs(newPos - wanderingEdgePos_[curI]) >= minFixedTravel;
        const int br = int(curI) / C, c = int(curI) % C;
        minBr = std::min(minBr, br);
        maxBr = std::max(maxBr, br);
        const auto visit = [&](int nbr, int nc) {
          if (nbr < 0 || nbr >= blockRowCount_ || nc < 0 || nc >= C) return;
          const size_t ni = size_t(nbr) * C + size_t(nc);
          if (seenW[ni] || !isWand(ni)) return;
          seenW[ni] = 1;
          comp.push_back(ni);
        };
        visit(br - 1, c);
        visit(br + 1, c);
        visit(br, c - 1);
        visit(br, c + 1);
      }
      if (fixedEdges >= 2)
        for (size_t idx : comp) fixedOverlay[idx] = 1;
      if (2 * (maxBr - minBr + 1) * opts_.blockRows < height_)
        for (size_t idx : comp) compactWand[idx] = 1;
    }
  }
  // Carry confirmed page membership across the same 4-connected wandering
  // object (a full-width in-page playing video extending past text margins),
  // without leaking into a separate sticky rail or a fixed-edge floating
  // overlay over the article (#1537).
  std::vector<size_t> wandQ;
  for (size_t i = 0; i < stay.size(); ++i)
    if (confirmedPage[i] && isWand(i) && !fixedOverlay[i]) wandQ.push_back(i);
  for (size_t head = 0; head < wandQ.size(); ++head) {
    const size_t i = wandQ[head];
    const int br = int(i) / C, c = int(i) % C;
    const auto visit = [&](int nbr, int nc) {
      if (nbr < 0 || nbr >= blockRowCount_ || nc < 0 || nc >= C) return;
      const size_t ni = size_t(nbr) * C + size_t(nc);
      if (confirmedPage[ni] || fixedOverlay[ni] || !isWand(ni)) return;
      confirmedPage[ni] = 1;
      wandQ.push_back(ni);
    };
    visit(br - 1, c);
    visit(br + 1, c);
    visit(br, c - 1);
    visit(br, c + 1);
  }
  std::vector<int> bandOfCell(static_cast<size_t>(C), -1);
  if (hasDyn_) {
    const int B = int(bandLo_.size()) - 1;
    for (int k = 0; k < B; ++k)
      for (int c = k == 0 ? 0 : bandLo_[size_t(k)]; c < (k == B - 1 ? C : bandLo_[size_t(k) + 1]); ++c)
        bandOfCell[size_t(c)] = k;
  }
  const auto blockOnDynPage = [&](size_t idx) {
    if (!hasDyn_) return false;
    const int br = int(idx) / C, c = int(idx) % C;
    const int k = bandOfCell[size_t(c)];
    if (k < 0) return false;
    int dynRows = 0, totalRows = 0;
    for (int y = br * R; y < std::min(H, (br + 1) * R); ++y) {
      ++totalRows;
      const long long p = newPos + y;
      dynRows += store_->has(p) && store_->isDyn(p, k);
    }
    return totalRows > 0 && 2 * dynRows >= totalRows;
  };
  std::vector<uint8_t> weak(stay.size(), 0);
  for (size_t i = 0; i < stay.size(); ++i) {
    if (excl_[i] || ghost_[i]) {  // the excluded rectangle and a loose part learn nothing
      stayed_[i] = thinStayed_[i] = wandering_[i] = wanderingPage_[i] = wanderingEdge_[i] = 0;
      if (excl_[i]) everWandering_[i] = 0;
      wanderingMinPos_[i] = wanderingMaxPos_[i] = wanderingEdgePos_[i] = 0;
      continue;
    }
    const unsigned s = stay[i], m = move[i], x = astray[i];
    // A block that keeps changing at its own place while the page moves (an
    // animated advertisement in a column that sticks or a floating player) is
    // not the page either. Inside the confirmed scrolling page, an in-page
    // playing video (or stacked full-height video feed such as YouTube Shorts)
    // must never pin unless a stationary boundary against moving text proves a
    // fixed floating overlay (#1537, #2510).
    if (x >= 3 && m == 0 && s < x && (fixedOverlay[i] || boxedByPinned[i] || !blockOnDynPage(i))) {
      if (fixedOverlay[i] || boxedByPinned[i]) {
        wanderingPage_[i] = 0;
      } else if (wandering_[i] == 0) {
        wanderingPage_[i] = confirmedPage[i];
      } else {
        wanderingPage_[i] |= confirmedPage[i];
      }
      if (wandering_[i] == 0) {
        wanderingMinPos_[i] = std::min(lastPos_, newPos);
        wanderingMaxPos_[i] = std::max(lastPos_, newPos);
      } else {
        wanderingMinPos_[i] = std::min({wanderingMinPos_[i], lastPos_, newPos});
        wanderingMaxPos_[i] = std::max({wanderingMaxPos_[i], lastPos_, newPos});
      }
      wandering_[i] = uint8_t(std::min(255, wandering_[i] + 1));
      if (wandering_[i] >= 2 && !wanderingPage_[i]) everWandering_[i] = 1;
      const long long span = wanderingMaxPos_[i] - wanderingMinPos_[i];
      if (wandering_[i] >= 3 && (!wanderingPage_[i] || (compactWand[i] && span >= height_)) && !pinned_[i]) {
        pinned_[i] = 1;
        changed = true;
      }
    } else if (m >= 3 || (!fixedOverlay[i] && !boxedByPinned[i] && blockOnDynPage(i))) {
      wandering_[i] = wanderingPage_[i] = wanderingEdge_[i] = 0;
      wanderingMinPos_[i] = wanderingMaxPos_[i] = wanderingEdgePos_[i] = 0;
    }
    const unsigned all = s + stayFlat[i];
    if (all >= 3 && all >= 3 * m) {
      stayed_[i] = uint8_t(std::min(255, stayed_[i] + 1));
      // A block that stays only flat (the plain inside of a banner) pins
      // after twice the steps: two plain boxes of a page that meet at one
      // place by chance do so for a step or two, a banner for every step.
      const int need = s >= 3 ? opts_.pinAfterSteps : 2 * opts_.pinAfterSteps;
      if (stayed_[i] >= need && !pinned_[i]) {
        pinned_[i] = 1;
        changed = true;
      }
      if (s >= 3 && s >= 3 * m) stillNow_[i] = 1;
      else if (s >= 2 && s > m) stillNow_[i] = 1;
    } else if (m >= 3 && m >= 3 * all) {
      stayed_[i] = 0;
      if (pinned_[i]) {
        pinned_[i] = 0;
        picAt_[i] = 0;
        changed = true;
      }
    } else {
      // Stays count in consecutive moving steps: look-alike parts of a page
      // that happen to meet at one place now and then (rows only the frame
      // before can test, where that test lands on a header) never add up.
      if (!pinned_[i]) stayed_[i] = 0;
      if (s >= 2 && s > m) stillNow_[i] = 1;
    }
    // A block whose only votes are rows that stayed, however few (a header's
    // bottom border, one row under its plain inside): the page is always
    // where it moved, so it stood still in this pair, where it is the edge
    // of something pinned or still (below). Held back as it is, not grown
    // into a region.
    if (!stillNow_[i] && m == 0 && x == 0 && all >= 1) weak[i] = 1;
    // Count consecutive moving steps a 1-2 px horizontal rule stays put without
    // touching stayed_/pinned_, so alignment and close() stay unchanged (#3862).
    thinStayed_[i] = (s >= 1 && m == 0 && x == 0) ? uint8_t(std::min(255, int(thinStayed_[i]) + 1)) : 0;
  }
  if (changed) closeMask();
  // Promote stationary 1-2 px horizontal rules outside the viewport's top and
  // bottom edge rows once they hold for pinAfterSteps consecutive moving steps.
  weakHold_.assign(weak.size(), 0);
  for (size_t i = 0; i < weak.size(); ++i) {
    const int br = int(i) / C;
    if (br > 0 && br + 1 < blockRowCount_ && weak[i] && stay[i] >= 1 && thinStayed_[i] >= opts_.pinAfterSteps)
      weakHold_[i] = 1;
  }
  // Bridge interior gaps (up to 16 cells) along a confirmed thin rule where a
  // sticky heading one step away masked `stay`, keeping only unbroken still cells.
  const std::vector<uint8_t> holdCore = weakHold_;
  for (int br = 1; br + 1 < blockRowCount_; ++br) {
    for (int prev = -1, c = 0; c < C; ++c) {
      if (!holdCore[size_t(br) * C + size_t(c)]) continue;
      if (prev >= 0 && c - prev > 1 && c - prev - 1 <= 16) {
        bool ok = true;
        for (int k = prev + 1; k < c && ok; ++k) {
          const size_t idx = size_t(br) * C + size_t(k);
          bool stillTex = false;
          for (int y = br * R; !stillTex && y < std::min(H, (br + 1) * R); ++y)
            stillTex = cur.cellTexRow(y)[k] && ref.cellTexRow(y)[k] && absDiff(cur.cellRow(y)[k], ref.cellRow(y)[k]) <= tol / 8;
          ok = !excl_[idx] && !ghost_[idx] && move[idx] == 0 && astray[idx] == 0 && stillTex;
        }
        for (int k = prev + 1; ok && k < c; ++k) weak[size_t(br) * C + size_t(k)] = weakHold_[size_t(br) * C + size_t(k)] = 1;
      }
      prev = c;
    }
  }
  // Keep 1-cell horizontal neighbours (such as rounded card corners) that also
  // had a weak stationary vote beside a confirmed thin rule.
  for (size_t i = 0; i < weak.size(); ++i) {
    if (!weak[i] || weakHold_[i]) continue;
    const int br = int(i) / C, c = int(i) % C;
    if ((c > 0 && holdCore[i - 1]) || (c + 1 < C && holdCore[i + 1])) {
      weakHold_[i] = 1;
      continue;
    }
    const bool above = br > 0 && (closed_[i - size_t(C)] || stillNow_[i - size_t(C)]);
    const bool below = br + 1 < blockRowCount_ && (closed_[i + size_t(C)] || stillNow_[i + size_t(C)]);
    if (!above && !below) weak[i] = 0;
  }
  // The flat inside of something that stood still or is pinned (a cookie
  // banner's plain colour beside its text): a flat cell looks the same at
  // its place and where the page moved it, so no vote can tell it from the
  // page's background, and two frames always agree on it. From each region
  // that stood still or is pinned, blocks of its own background colour (the
  // most common flat cell in it) that are flat in both frames, strictly
  // where they were and not the page's colour are held back with it; a flat
  // part of the page beside a side bar has another colour and stays.
  {
    const int Rb = blockRowCount_, strict = int(tol / 8);
    // The page's colour: the first screen's most common one, and any colour
    // behind the text that moved with the page in this pair (an eighth of
    // it or more). A first screen can be mostly something else: a footer
    // where a capture starts at the end, a picture at the top. Counted when
    // first needed.
    std::array<uint8_t, 256> pageBin{};
    const int reach = int(tol / 64);
    {
      std::array<int, 256> behind{};
      int behindAll = 0;
      for (int br = 0; br < Rb; ++br)
        for (int c = 0; c < C; ++c) {
          const size_t i = size_t(br) * C + c;
          if (move[i] < 3 || move[i] < 3u * (stay[i] + stayFlat[i])) continue;
          for (int y = br * R; y < std::min(H, (br + 1) * R); y += 2)  // every other row is enough
            if (!cur.cellTexRow(y)[c]) {
              ++behind[size_t(std::min(255, cur.cellRow(y)[c] / 64))];
              ++behindAll;
              // And as a colour, every fourth row.
              if (((y - br * R) & 3) == 0)
                noteBehindColour(cur.sampleRow(y)[c]);
            }
        }
      for (int b = 0; b < 256; ++b) {
        int n = 0;
        for (int k = std::max(0, b - reach); k <= std::min(255, b + reach); ++k) n += behind[size_t(k)];
        pageBin[size_t(b)] = behindAll > 0 && 8 * n >= behindAll;
        behindSeen_[size_t(b)] += uint64_t(behind[size_t(b)]);
      }
    }
    const auto nearBgColour = [&](uint32_t a, uint32_t b) { return nearRgb(a, b, 12); };
    const auto rgbBright = [](uint32_t col) {
      return ((col & 0xFFu) + 2u * ((col >> 8) & 0xFFu) + ((col >> 16) & 0xFFu)) * 16u;
    };
    const auto isActiveBg = [&](int colour, uint32_t rgb, bool hasRgb) {
      if (hasRgb)
        return nearRgb(rgb, activeBgColour_, 12) &&
               absDiff(uint16_t(colour), uint16_t(activeBgCell_)) <= std::max(tol, 768u);
      const int bin = std::min(255, colour / 64);
      return absDiff(uint16_t(bin * 64 + 32), uint16_t(activeBgCell_)) <= tol;
    };
    const auto pageLike = [&](int colour, uint32_t rgb, bool hasRgb) {
      const int bin = std::min(255, colour / 64);
      if (pageSwitched_) {
        if (isActiveBg(colour, rgb, hasRgb)) return true;
        return pageBin[size_t(bin)] != 0;
      }
      if (absDiff(uint16_t(bin * 64 + 32), pageCell_) <= tol) return true;
      return pageBin[size_t(bin)] != 0;
    };
    // The page's own background so far (#1538): the colour most often behind
    // the text that moved with the page, over every pair learned from.
    int pageBg = -1;
    {
      uint64_t best = 0;
      for (int b = 0; b < 256; ++b) {
        uint64_t n = 0;
        for (int k = std::max(0, b - reach); k <= std::min(255, b + reach); ++k) n += behindSeen_[size_t(k)];
        if (n > best) {
          best = n;
          pageBg = b;
        }
      }
      pageBgBin_ = pageBg;
    }
    const auto pageBackground = [&](int colour, uint32_t rgb, bool hasRgb) {
      if (pageSwitched_) return isActiveBg(colour, rgb, hasRgb);
      const int bin = std::min(255, colour / 64);
      return absDiff(uint16_t(bin * 64 + 32), pageCell_) <= tol || (pageBg >= 0 && std::abs(bin - pageBg) <= reach);
    };
    // A block's flat colour: every cell of its rows one colour in both frames,
    // strictly where it was, not the active page background;
    // else -1 (flatRaw). flatAt: and no colour of the page's in this pair
    // either. Found when first asked (the flood looks only around what stood
    // still).
    std::vector<int> flatColour(stillNow_.size(), -2);
    std::vector<uint32_t> flatRgb(stillNow_.size(), 0);
    const auto flatRaw = [&](size_t i) {
      int& out = flatColour[i];
      if (out != -2) return out;
      out = -1;
      const int br = int(i) / C, c = int(i) % C;
      if (excl_[i]) return out;
      int colour = -1;
      bool ok = true;
      // One colour down all its rows, in both frames: also the first block
      // of a banner, whose top row differs from the page above it (#1538).
      for (int y = br * R; ok && y < std::min(H, (br + 1) * R); ++y) {
        const uint16_t a = cur.cellRow(y)[c], b = ref.cellRow(y)[c];
        ok = int(absDiff(a, b)) <= strict && (colour < 0 || int(absDiff(a, uint16_t(colour))) <= strict);
        if (colour < 0) colour = a;
      }
      if (ok) {
        const uint32_t rgb = cur.sampleRow(std::min(H - 1, br * R + R / 2))[c];
        const bool isPage =
            pageSwitched_ ? isActiveBg(colour, rgb, true) : absDiff(uint16_t(colour), pageCell_) <= tol;
        if (!isPage) {
          out = colour;
          flatRgb[i] = rgb;
        }
      }
      return out;
    };
    const auto flatAt = [&](size_t i) {
      const int colour = flatRaw(i);
      return colour >= 0 && !pageLike(colour, flatRgb[i], true) ? colour : -1;
    };

    // Blocks whose text moved with the page in this pair and nothing in them
    // stayed, and the plain colour that text stands on: the same right above
    // and right below it, because a block across a banner's edge has the
    // page's colour on one side of its text and the banner's on the other.
    // Kept for some frames, as the page's proofs are: a step over half the
    // page's height shows no text twice in the middle rows (#3263).
    // A move of the whole view takes the bars' own text along: it tells nothing.
    constexpr int kBgCap = 1 << 24;
    const auto capAdd = [&](int a, int b) { return a >= kBgCap - b ? kBgCap : a + b; };
    std::array<MissedBg, 16> stepBg{};
    int stepBgAll = 0;
    const auto noteBg = [&](std::array<MissedBg, 16>& table, uint32_t col, int add) {
      size_t rarest = 0;
      for (size_t k = 0; k < table.size(); ++k) {
        if (table[k].count && nearBgColour(table[k].colour, col)) {
          table[k].count = capAdd(table[k].count, add);
          if (table[k].colour == col) {
            table[k].modeCount = capAdd(table[k].modeCount, add);
          } else if (add >= table[k].modeCount) {
            table[k].colour = col;
            table[k].modeCount = add - table[k].modeCount;
          } else {
            table[k].modeCount -= add;
          }
          return;
        }
        if (table[k].count < table[rarest].count) rarest = k;
      }
      table[rarest].colour = col;
      table[rarest].count = std::min(kBgCap, add);
      table[rarest].modeCount = std::min(kBgCap, add);
    };
    if (viewMoved_) std::fill(textAt_.begin(), textAt_.end(), 0);
    for (size_t i = 0; i < move.size() && !viewMoved_; ++i) {
      if (move[i] <= stay[i] + stayFlat[i] + astray[i] || stillNow_[i] || closed_[i] || excl_[i] || ghost_[i]) continue;
      const int c = int(i) % C, top = int(i) / C * R, end = std::min(H, top + R);
      int y0 = top, y1 = end - 1;
      while (y0 < end && !cur.cellTexRow(y0)[c]) ++y0;
      while (y1 > y0 && !cur.cellTexRow(y1)[c]) --y1;
      if (y0 == end) continue;
      // Plain is two rows alike: a letter's soft edge shows no texture either.
      const auto plain = [&](int y, int next) {
        return !cur.cellTexRow(y)[c] && !cur.cellTexRow(next)[c] &&
               int(absDiff(cur.cellRow(y)[c], cur.cellRow(next)[c])) <= strict;
      };
      const int lo = std::max(1, y0 - 2 * R), hi = std::min(H - 2, y1 + 2 * R);
      while (y0 > lo && !plain(y0, y0 - 1)) --y0;
      while (y1 < hi && !plain(y1, y1 + 1)) ++y1;
      if (!plain(y0, y0 - 1) || !plain(y1, y1 + 1) || int(absDiff(cur.cellRow(y0)[c], cur.cellRow(y1)[c])) > strict) continue;
      textOn_[i] = cur.cellRow(y0)[c];
      textAt_[i] = frameSerial_;
      const uint32_t rgb0 = cur.sampleRow(y0)[c], rgb1 = cur.sampleRow(y1)[c];
      if (nearBgColour(rgb0, rgb1) && int(absDiff(cur.cellRow(y0)[c], uint16_t(rgbBright(rgb0)))) <= strict &&
          int(absDiff(cur.cellRow(y1)[c], uint16_t(rgbBright(rgb1)))) <= strict) {
        noteBg(stepBg, rgb0, 1);
        ++stepBgAll;
      }
      // And where it came from: after a long step only the frame before
      // shows text of the page in the rows the step brought in.
      const int from = (top + end) / 2 + d;
      if (from < 0 || from >= H) continue;
      const size_t was = size_t(std::min(from / R, blockRowCount_ - 1)) * C + c;
      textOn_[was] = cur.cellRow(y0)[c];
      textAt_[was] = frameSerial_;
    }
    if (!viewMoved_ && stepBgAll >= 16) {
      int stepActive = 0;
      for (const MissedBg& s : stepBg)
        if (s.count && nearBgColour(s.colour, activeBgColour_)) stepActive += s.count;
      // Plain background across rows that actually move (outside pinned bars
      // and side margins): a boxed card or tall code block leaves the page's
      // own colour in the margins beside it, whereas a full-width colour turn
      // clears it from both text and moving rows' margins (#3657).
      std::vector<uint8_t> rowMoved(size_t(Rb), 0);
      for (int br = 0; br < Rb; ++br)
        for (int c = cellLo_; c < cellHi_; ++c) {
          const size_t idx = size_t(br) * C + size_t(c);
          if (move[idx] >= 3 && move[idx] >= 3u * (stay[idx] + stayFlat[idx]) &&
              !stillNow_[idx] && !closed_[idx] && !excl_[idx] && !ghost_[idx]) {
            rowMoved[size_t(br)] = 1;
            break;
          }
        }
      std::array<MissedBg, 16> stepEdge{};
      int rowPlainAll = 0, rowPlainActive = 0, rowEdgeAll = 0, rowEdgeActive = 0;
      const int minEdgeSpan = std::max(8, (cellHi_ - cellLo_) / 2);
      for (int br = 0; br < Rb; ++br) {
        if (!rowMoved[size_t(br)]) continue;
        const int y = std::min(H - 2, br * R + R / 2);
        if (y < 0) continue;
        const uint16_t* cRow0 = cur.cellRow(y);
        const uint16_t* cRow1 = cur.cellRow(y + 1);
        const uint16_t* tRow0 = cur.cellTexRow(y);
        const uint16_t* tRow1 = cur.cellTexRow(y + 1);
        const uint32_t* sRow0 = cur.sampleRow(y);
        const auto plainRgb = [&](int c, uint32_t& outRgb) {
          const size_t idx = size_t(br) * C + size_t(c);
          if (stillNow_[idx] || closed_[idx] || excl_[idx] || ghost_[idx]) return false;
          if (tRow0[c] || tRow1[c] || int(absDiff(cRow0[c], cRow1[c])) > strict) return false;
          const uint32_t rgb = sRow0[c];
          if (int(absDiff(cRow0[c], uint16_t(rgbBright(rgb)))) > strict) return false;
          outRgb = rgb;
          return true;
        };
        int leftC = -1, rightC = -1;
        for (int c = cellLo_; c < cellHi_; ++c) {
          const size_t idx = size_t(br) * C + size_t(c);
          if (stillNow_[idx] || closed_[idx] || excl_[idx] || ghost_[idx]) continue;
          if (leftC < 0) leftC = c;
          rightC = c;
          uint32_t rgb = 0;
          if (plainRgb(c, rgb)) {
            ++rowPlainAll;
            if (nearBgColour(rgb, activeBgColour_)) ++rowPlainActive;
          }
        }
        // A new page colour must reach both side edges of the scrolling area
        // on moving rows so centered cards, panels and code blocks never take
        // over as the page's background (#3657).
        if (leftC >= 0 && rightC - leftC + 1 >= minEdgeSpan) {
          uint32_t colL = 0, colR = 0;
          bool hasL = false, hasR = false;
          for (int c = leftC; c <= std::min(rightC, leftC + 2); ++c)
            if (plainRgb(c, colL)) {
              hasL = true;
              break;
            }
          for (int c = rightC; c >= std::max(leftC, rightC - 2); --c)
            if (plainRgb(c, colR)) {
              hasR = true;
              break;
            }
          if (hasL && hasR && nearBgColour(colL, colR)) {
            noteBg(stepEdge, colL, 1);
            ++rowEdgeAll;
            if (nearBgColour(colL, activeBgColour_)) ++rowEdgeActive;
          }
        }
      }
      // When moving rows' outer edges already left the active colour, require
      // half of moving-text background samples (not 1/16) to match it so thick
      // white letter strokes or bright photo details cannot veto a full-width
      // colour turn while a boxed content column still keeps its colour (#3657).
      const bool stepHasActive =
          rowEdgeAll >= 4 ? 2 * stepActive >= stepBgAll : 16 * stepActive >= stepBgAll;
      if (stepHasActive || (rowPlainAll >= 32 && 8 * rowPlainActive >= rowPlainAll) ||
          (rowEdgeAll >= 4 && 4 * rowEdgeActive >= rowEdgeAll)) {
        activeBgMissRows_ = 0;
        missBg_ = {};
        missBgAll_ = 0;
        missEdge_ = {};
        missEdgeAll_ = 0;
      } else {
        activeBgMissRows_ = capAdd(activeBgMissRows_, std::abs(d));
        for (const MissedBg& s : stepBg)
          if (s.count) noteBg(missBg_, s.colour, s.count);
        missBgAll_ = capAdd(missBgAll_, stepBgAll);
        for (const MissedBg& s : stepEdge)
          if (s.count) noteBg(missEdge_, s.colour, s.count);
        missEdgeAll_ = capAdd(missEdgeAll_, rowEdgeAll);
        if (activeBgMissRows_ >= std::max(1, H / 6) && missBgAll_ >= 32 && missEdgeAll_ >= 8) {
          uint32_t bestCol = 0;
          int bestEdge = 0, bestText = -1;
          for (const MissedBg& s : missEdge_) {
            if (!s.count || nearBgColour(s.colour, activeBgColour_)) continue;
            int edgeTotal = 0;
            for (const MissedBg& t : missEdge_)
              if (t.count && nearBgColour(t.colour, s.colour)) edgeTotal = capAdd(edgeTotal, t.count);
            if (2 * edgeTotal < missEdgeAll_) continue;
            int textTotal = 0;
            for (const MissedBg& t : missBg_)
              if (t.count && nearBgColour(t.colour, s.colour)) textTotal = capAdd(textTotal, t.count);
            // The new colour must also sit behind a meaningful share of moving
            // text, so scrolling side gutters around a boxed content column
            // cannot take over as the page background (#3657).
            if (textTotal <= 0 || 4 * textTotal < missBgAll_) continue;
            if (edgeTotal > bestEdge || (edgeTotal == bestEdge && textTotal > bestText)) {
              bestEdge = edgeTotal;
              bestText = textTotal;
              bestCol = s.colour;
            }
          }
          if (bestEdge > 0) {
            activeBgColour_ = bestCol;
            activeBgCell_ = rgbBright(bestCol);
            // Keep pageSwitched_ set even if the page later returns to
            // pageColour_: behindSeen_ and behindColours_ accumulated every
            // earlier section, so falling back to them would still treat the
            // previous section's colour as the page background.
            pageSwitched_ = true;
            activeBgMissRows_ = 0;
            missBg_ = {};
            missBgAll_ = 0;
            missEdge_ = {};
            missEdgeAll_ = 0;
          }
        }
      }
    }
    // Not in a column where something stood still among the page's rows: what
    // moves there may be that part, come loose (a side menu at the page's end).
    std::vector<uint8_t> stood(size_t(C), 0);
    for (size_t k = 0; k < pinned_.size(); ++k)
      if ((pinned_[k] || released_[k]) && !beyond[k / size_t(C)]) stood[k % size_t(C)] = 1;
    std::vector<size_t> texts;
    for (size_t k = 0; k < textAt_.size(); ++k)
      if (textAt_[k] && frameSerial_ - textAt_[k] <= kAreaFrames && !stood[k % size_t(C)] && !excl_[k] && !ghost_[k]) texts.push_back(k);

    std::vector<uint8_t> flooded(stillNow_.size(), 0);
    std::vector<int> floodId(stillNow_.size(), -1), pageId(stillNow_.size(), -1);
    int regions = 0;
    std::vector<uint8_t> seed(stillNow_.size(), 0), seen(stillNow_.size(), 0);
    for (size_t i = 0; i < seed.size(); ++i) seed[i] = stillNow_[i] || closed_[i];
    std::vector<int> part, stack;
    std::array<int, 256> count{};
    std::array<uint32_t, 256> partRgb{};
    std::array<int, 256> partRgbCount{};
    for (size_t s0 = 0; s0 < seed.size(); ++s0) {
      if (!seed[s0] || seen[s0]) continue;
      // One region that stood still or is pinned, and its background colour.
      part.clear();
      count.fill(0);
      if (pageSwitched_) {
        partRgb.fill(0);
        partRgbCount.fill(0);
      }
      stack.assign(1, int(s0));
      seen[s0] = 1;
      while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        part.push_back(i);
        const int br = i / C, c = i % C;
        for (int y = br * R; y < std::min(H, (br + 1) * R); y += 2)  // every other row is enough
          if (!cur.cellTexRow(y)[c]) {
            const size_t bin = size_t(std::min(255, cur.cellRow(y)[c] / 64));
            ++count[bin];
            if (pageSwitched_) {
              const uint32_t rgb = cur.sampleRow(y)[c];
              if (int(absDiff(cur.cellRow(y)[c], uint16_t(rgbBright(rgb)))) <= strict) {
                if (partRgbCount[bin] == 0) {
                  partRgb[bin] = rgb;
                  partRgbCount[bin] = 1;
                } else if (nearRgb(partRgb[bin], rgb, 12)) {
                  ++partRgbCount[bin];
                } else if (--partRgbCount[bin] == 0) {
                  partRgb[bin] = rgb;
                  partRgbCount[bin] = 1;
                }
              }
            }
          }
        const int nb[4] = {br > 0 ? i - C : -1, br + 1 < Rb ? i + C : -1, c > 0 ? i - 1 : -1, c + 1 < C ? i + 1 : -1};
        for (int k : nb)
          if (k >= 0 && seed[size_t(k)] && !seen[size_t(k)]) {
            seen[size_t(k)] = 1;
            stack.push_back(k);
          }
      }
      int bg = -1, best = 0;
      uint32_t bgRgb = 0;
      bool hasBgRgb = false;
      for (int v = 0; v < 256; ++v)
        if (count[size_t(v)] > best) {
          best = count[size_t(v)];
          bg = v * 64 + 32;
          bgRgb = partRgb[size_t(v)];
          hasBgRgb = partRgbCount[size_t(v)] > 0;
        }
      // A pinned part's own plain colour (#1538: a cookie banner's sides out
      // to the frame's edges over a page's empty margins) is held back with
      // it unless it is the page's own background so far, also where
      // something of that colour moves with the page in this pair (a dark
      // photo, an advertisement in the banner's colour).
      if (bg < 0 || pageBackground(bg, bgRgb, hasBgRgb)) continue;
      const auto flatOf = [&](size_t i) {
        const int colour = flatRaw(i);
        return colour >= 0 && !pageBackground(colour, flatRgb[i], true) ? colour : -1;
      };
      const int id = regions++;
      // Its own blocks of that colour are where its edge is looked for.
      for (int i : part)
        if (flatOf(size_t(i)) >= 0 && absDiff(uint16_t(flatOf(size_t(i))), uint16_t(bg)) <= tol &&
            (!pageSwitched_ || !hasBgRgb || nearRgb(flatRgb[size_t(i)], bgRgb, 12))) {
          flooded[size_t(i)] = 1;
          floodId[size_t(i)] = id;
        }
      // Its flat blocks of that colour, joined to it. Text on the same colour
      // that moved with the page takes the blocks nearer to it (#3263): Kate's
      // line numbers stand on the grey of the tool bar beside them, and the
      // whole column was held back with that bar.
      // Text seen moving there before counts only in columns where such text
      // moves in this pair too: an advertisement moves with the page until it
      // sticks.
      std::vector<int> page, next;
      std::vector<uint8_t> moves(size_t(C), 0);
      const auto onBg = [&](size_t k) { return absDiff(textOn_[k], uint16_t(bg)) <= tol; };
      for (size_t k : texts)
        if (textAt_[k] == frameSerial_ && onBg(k)) moves[k % size_t(C)] = 1;
      for (size_t k : texts)
        if (moves[k % size_t(C)] && onBg(k) && !stillNow_[k] && !closed_[k]) {
          pageId[k] = id;
          page.push_back(int(k));
        }
      const auto grow = [&](std::vector<int>& from, bool toPage) {
        next.clear();
        for (int i : from) {
          const int br = i / C, c = i % C;
          const int nb[4] = {br > 0 ? i - C : -1, br + 1 < Rb ? i + C : -1, c > 0 ? i - 1 : -1, c + 1 < C ? i + 1 : -1};
          for (int k : nb) {
            if (k < 0 || seed[size_t(k)] || stillNow_[size_t(k)] || pageId[size_t(k)] == id) continue;
            const int fc = flatOf(size_t(k));
            if (fc < 0 || absDiff(uint16_t(fc), uint16_t(bg)) > tol) continue;
            if (pageSwitched_ && hasBgRgb && !nearRgb(flatRgb[size_t(k)], bgRgb, 12)) continue;
            if (toPage) {
              pageId[size_t(k)] = id;
            } else {
              stillNow_[size_t(k)] = 1;
              flooded[size_t(k)] = 1;
              floodId[size_t(k)] = id;
            }
            next.push_back(k);
          }
        }
        from.swap(next);
      };
      for (stack = part; !stack.empty(); grow(stack, false)) grow(page, true);
    }
    // And its edge: a flat block beside a block of its background, of
    // another colour (the banner's border or shadow, half in a cell), one
    // block deep. Not beside a side bar's own edge: the page next to it is
    // the page.
    for (size_t i = 0; i < flooded.size(); ++i) {
      if (!flooded[i]) continue;
      const int br = int(i) / C, c = int(i) % C;
      const int nb[4] = {br > 0 ? int(i) - C : -1, br + 1 < Rb ? int(i) + C : -1, c > 0 ? int(i) - 1 : -1, c + 1 < C ? int(i) + 1 : -1};
      for (int k : nb)
        if (k >= 0 && !stillNow_[size_t(k)] && pageId[size_t(k)] < 0 && flatAt(size_t(k)) >= 0) stillNow_[size_t(k)] = 1;
    }
    // And what its flat inside surrounds (a white button on a dark banner,
    // of the page's own colour, which nothing votes on): what lies between
    // two of its blocks in a block row, up to 32 cells, or in a column, up
    // to 8 blocks.
    if (regions > 0) {
      for (int br = 0; br < Rb; ++br) {
        int lastC = -1, lastId = -1;
        for (int c = 0; c < C; ++c) {
          const int id = floodId[size_t(br) * C + c];
          if (id < 0) continue;
          if (id == lastId && c - lastC > 1 && c - lastC - 1 <= 32)
            for (int k = lastC + 1; k < c; ++k)
              if (pageId[size_t(br) * C + k] < 0) stillNow_[size_t(br) * C + k] = 1;
          lastC = c;
          lastId = id;
        }
      }
      for (int c = 0; c < C; ++c) {
        int lastR = -1, lastId = -1;
        for (int br = 0; br < Rb; ++br) {
          const int id = floodId[size_t(br) * C + c];
          if (id < 0) continue;
          if (id == lastId && br - lastR > 1 && br - lastR - 1 <= 8)
            for (int k = lastR + 1; k < br; ++k)
              if (pageId[size_t(k) * C + c] < 0) stillNow_[size_t(k) * C + c] = 1;
          lastR = br;
          lastId = id;
        }
      }
    }
  }
  // What a frame offers the image: not what is pinned, nor what stood still
  // in this pair, its short gaps in a column closed (a side bar that has
  // just stuck holds back the flat rows between its items too) and widened
  // by a block. A step over half the frame leaves rows in its middle that
  // neither frame shows twice, so nothing there can vote: the pair's still
  // parts are closed as pinned parts are, across those rows. Then the blocks
  // that stood still by a row or two (above), as they are: closed or widened,
  // a few such blocks of a side bar's items would hold back the page between
  // them. A pinned part that ends one cell short of the frame's edge holds
  // that cell back too: a banner's border down its edge looks the same
  // wherever the page moved it, so nothing votes on it, and two frames always
  // agree on it.
  // A pinned bar across a third of the frame or more and a third of its
  // height or less (a banner at the bottom, a header) offers the image
  // nothing in its whole rectangle (#1538): a banner's border down its side
  // looks the same at every row of it, so no pair of frames shows it standing
  // still, and it was in every row of the image. (It still votes: steps over
  // half the frame need every lane of evidence.)
  // Measured twice: by its pinned blocks alone, and by them with what stood
  // still joined to them (a header whose pinned part is its title, with its
  // bottom line across the whole width that has only stood still so far:
  // the plain white beside the title is the header's too).
  const auto bars = [&] {
    std::vector<uint8_t> joined(blocked_.size());
    for (size_t i = 0; i < joined.size(); ++i) joined[i] = blocked_[i] | closed_[i];
    // A line across the frame learned with gaps (where the page beside it
    // happened to look the same) is one line: gaps of up to 32 cells in a
    // block row are closed, as a banner's flat inside is.
    for (int r = 0; r < blockRowCount_; ++r) {
      uint8_t* row = &joined[size_t(r) * C];
      for (int c = 0, last = -1; c < C; ++c) {
        if (!row[c]) continue;
        if (last >= 0 && c - last > 1 && c - last - 1 <= 32) std::fill(row + last + 1, row + c, uint8_t(1));
        last = c;
      }
    }
    std::vector<uint8_t> hold(blocked_.size(), 0);
    std::vector<int> part(closed_.size());
    std::vector<int> stack;
    for (const std::vector<uint8_t>* in : {&closed_, &joined}) {
      std::fill(part.begin(), part.end(), -1);
      for (int i = 0; i < blockRowCount_ * C; ++i) {
        if (!closed_[size_t(i)] || part[size_t(i)] >= 0) continue;
        int r0 = blockRowCount_, r1 = -1, c0 = C, c1 = -1;
        part[size_t(i)] = i;
        stack.assign(1, i);
        while (!stack.empty()) {
          const int j = stack.back();
          stack.pop_back();
          const int r = j / C, c = j % C;
          r0 = std::min(r0, r);
          r1 = std::max(r1, r);
          c0 = std::min(c0, c);
          c1 = std::max(c1, c);
          // Not up or down the frame's two outermost columns: the window's
          // scroll bar there stands still in every row, and joined a header
          // to the 280 rows below it after a step of 806 rows; those rows,
          // shown by that frame only, were painted flat (#1837, GitHub on
          // Cinnamon).
          const bool edge = c < 2 || c >= C - 2;
          const int nb[4] = {r > 0 && !edge ? j - C : -1, r + 1 < blockRowCount_ && !edge ? j + C : -1, c > 0 ? j - 1 : -1,
                             c + 1 < C ? j + 1 : -1};
          for (int k : nb)
            if (k >= 0 && (*in)[size_t(k)] && part[size_t(k)] < 0) {
              part[size_t(k)] = i;
              stack.push_back(k);
            }
        }
        if ((c1 - c0 + 1) * 3 < C || (r1 - r0 + 1) * 3 > blockRowCount_) continue;
        if (pageSwitched_) {
          // After a colour switch, extend a pinned bar to a stationary
          // horizontal border line 1-2 block rows outside it when no moving
          // text lies between them (for example a bar matching the new colour
          // whose plain interior is no longer flood-filled). Expand columns
          // only along contiguous border cells touching [c0, c1].
          const auto isBorderCell = [&](int r, int c) {
            const size_t k = size_t(r) * C + size_t(c);
            return !excl_[k] && stay[k] >= 1 && move[k] == 0 && astray[k] == 0;
          };
          const auto borderRow = [&](int r, int& loC, int& hiC) {
            int kept = 0;
            for (int c = c0; c <= c1; ++c)
              if (isBorderCell(r, c)) ++kept;
            if (kept < 16 || 4 * kept < (c1 - c0 + 1)) return false;
            loC = c0;
            hiC = c1;
            while (loC > 0 && isBorderCell(r, loC - 1)) --loC;
            while (hiC + 1 < C && isBorderCell(r, hiC + 1)) ++hiC;
            return true;
          };
          const auto plainGap = [&](int r) {
            for (int c = c0; c <= c1; ++c) {
              const size_t k = size_t(r) * C + size_t(c);
              if (move[k] >= 3 || astray[k] >= 3) return false;
            }
            return true;
          };
          for (int step = 1; step <= 2 && r0 - step >= 0; ++step) {
            if (step == 2 && !plainGap(r0 - 1)) break;
            int loC = c0, hiC = c1;
            if (borderRow(r0 - step, loC, hiC)) {
              r0 -= step;
              c0 = loC;
              c1 = hiC;
              break;
            }
          }
          for (int step = 1; step <= 2 && r1 + step < blockRowCount_; ++step) {
            if (step == 2 && !plainGap(r1 + 1)) break;
            int loC = c0, hiC = c1;
            if (borderRow(r1 + step, loC, hiC)) {
              r1 += step;
              c0 = loC;
              c1 = hiC;
              break;
            }
          }
        }
        for (int r = r0; r <= r1; ++r)
          for (int c = c0; c <= c1; ++c) hold[size_t(r) * C + c] = 1;
      }
    }
    for (size_t i = 0; i < hold.size(); ++i) blocked_[i] |= hold[i];
  };
  const auto lastly = [&] {
    bars();
    for (size_t i = 0; i < weak.size(); ++i) blocked_[i] |= weak[i];
    if (C < 3) return;
    for (int r = 0; r < blockRowCount_; ++r) {
      uint8_t* o = &blocked_[size_t(r) * C];
      const uint8_t* p = &closed_[size_t(r) * C];
      o[0] |= p[1];
      o[C - 1] |= p[C - 2];
    }
  };
  if (2 * std::abs(d) > H) {
    std::vector<uint8_t> either(pinned_.size());
    for (size_t i = 0; i < either.size(); ++i) either[i] = pinned_[i] | stillNow_[i];
    close(either, blocked_, true);
    lastly();
    return;
  }
  const int Rb = blockRowCount_;
  std::vector<uint8_t> still = stillNow_;
  for (int c = 0; c < C; ++c) {
    int last = -1;
    for (int r = 0; r < Rb; ++r) {
      if (!stillNow_[size_t(r) * C + c]) continue;
      if (last >= 0 && r - last > 1 && r - last - 1 <= 6)
        for (int k = last + 1; k < r; ++k) still[size_t(k) * C + c] = 1;
      last = r;
    }
  }
  std::vector<uint8_t> noCrossFromLeft, noCrossFromRight;
  paneNoCross(noCrossFromLeft, noCrossFromRight);
  std::vector<uint8_t> wide(still.size(), 0);
  for (int r = 0; r < Rb; ++r) {
    const uint8_t* in = &still[size_t(r) * C];
    uint8_t* o = &wide[size_t(r) * C];
    for (int c = 0; c < C; ++c) {
      uint8_t v = in[c];
      if (c > 0 && !noCrossFromLeft[size_t(c)]) v |= in[c - 1];
      if (c + 1 < C && !noCrossFromRight[size_t(c)]) v |= in[c + 1];
      o[c] = v;
    }
  }
  blocked_ = closed_;
  for (int r = 0; r < Rb; ++r) {
    uint8_t* o = &blocked_[size_t(r) * C];
    const uint8_t* mid = &wide[size_t(r) * C];
    const uint8_t* up = r > 0 ? mid - C : mid;
    const uint8_t* dn = r + 1 < Rb ? mid + C : mid;
    for (int c = 0; c < C; ++c) o[c] |= up[c] | mid[c] | dn[c];
  }
  lastly();
}

// The closed mask: pinned blocks, plus the holes of a pinned part (the flat
// inside of a box has nothing that could vote) up to closeFraction of the
// frame, within one connected part.
void ScrollTracker::close(const std::vector<uint8_t>& src, std::vector<uint8_t>& out, bool lists) const {
  const int C = cells_, R = blockRowCount_;
  out = src;
  std::vector<int> label(size_t(R) * C, -1);
  int next = 0;
  std::vector<int> stack;
  for (int i = 0; i < R * C; ++i) {
    if (!src[size_t(i)] || label[size_t(i)] >= 0) continue;
    label[size_t(i)] = next;
    stack.push_back(i);
    while (!stack.empty()) {
      const int j = stack.back();
      stack.pop_back();
      // One part: pinned blocks up to three blocks apart (the lines of a
      // side bar's text, with the flat rows between them).
      const int r = j / C, c = j % C;
      for (int rr = std::max(0, r - 3); rr <= std::min(R - 1, r + 3); ++rr)
        for (int cc = std::max(0, c - 3); cc <= std::min(C - 1, c + 3); ++cc) {
          const int k = rr * C + cc;
          if (src[size_t(k)] && label[size_t(k)] < 0) {
            label[size_t(k)] = next;
            stack.push_back(k);
          }
        }
    }
    ++next;
  }
  const int vGap = std::max(1, int(opts_.closeFraction * R));
  const int hGap = std::max(1, int(opts_.closeWidthFraction * C));
  // With `lists`, for a pair whose step is over half the frame (#1538): down
  // a column, the parts of one side bar's list are one thing however far
  // apart (narrow parts, under a third of the width, sharing columns, with
  // their left or right edges aligned). Such a step leaves the list's middle
  // rows in one frame only, never learned, between the rows learned above
  // and below them.
  std::vector<int> column(static_cast<size_t>(next));
  std::iota(column.begin(), column.end(), 0);
  if (lists) {
    std::vector<int> c0(static_cast<size_t>(next), C), c1(static_cast<size_t>(next), -1);
    for (int i = 0; i < R * C; ++i) {
      const int l = label[size_t(i)];
      if (l < 0) continue;
      c0[size_t(l)] = std::min(c0[size_t(l)], i % C);
      c1[size_t(l)] = std::max(c1[size_t(l)], i % C);
    }
    const auto find = [&](int i) {
      while (column[size_t(i)] != i) i = column[size_t(i)] = column[size_t(column[size_t(i)])];
      return i;
    };
    for (int a = 0; a < next; ++a)
      for (int b = a + 1; b < next; ++b) {
        const int wa = c1[size_t(a)] - c0[size_t(a)] + 1, wb = c1[size_t(b)] - c0[size_t(b)] + 1;
        const int overlap = std::min(c1[size_t(a)], c1[size_t(b)]) - std::max(c0[size_t(a)], c0[size_t(b)]) + 1;
        if (std::max(wa, wb) * 3 < C && overlap * 2 >= std::min(wa, wb) &&
            (std::abs(c0[size_t(a)] - c0[size_t(b)]) <= 2 || std::abs(c1[size_t(a)] - c1[size_t(b)]) <= 2))
          column[size_t(find(a))] = find(b);
      }
    for (int l = 0; l < next; ++l) column[size_t(l)] = find(l);
  }
  for (int c = 0; c < C; ++c) {
    int lastR = -1, lastL = -1;
    for (int r = 0; r < R; ++r) {
      const int l0 = label[size_t(r) * C + c];
      if (l0 < 0) continue;
      const int l = column[size_t(l0)];
      if (lastL == l && r - lastR > 1 && r - lastR - 1 <= vGap)
        for (int k = lastR + 1; k < r; ++k) out[size_t(k) * C + c] = 1;
      lastR = r;
      lastL = l;
    }
  }
  // Such a list's rows that no part of it holds, between rows that do: across
  // its whole width (an entry in those rows can be longer than any learned).
  if (lists) {
    std::vector<int> c0(static_cast<size_t>(next), C), c1(static_cast<size_t>(next), -1), parts(static_cast<size_t>(next), 0);
    std::vector<int> seenLabel(static_cast<size_t>(next), 0);
    for (int i = 0; i < R * C; ++i) {
      const int l0 = label[size_t(i)];
      if (l0 < 0) continue;
      const size_t g = size_t(column[size_t(l0)]);
      c0[g] = std::min(c0[g], i % C);
      c1[g] = std::max(c1[g], i % C);
      if (!seenLabel[size_t(l0)]) {
        seenLabel[size_t(l0)] = 1;
        ++parts[g];
      }
    }
    std::vector<uint8_t> holds(static_cast<size_t>(R));
    for (int g = 0; g < next; ++g) {
      if (parts[size_t(g)] < 2) continue;
      for (int r = 0; r < R; ++r) {
        holds[size_t(r)] = 0;
        for (int c = c0[size_t(g)]; c <= c1[size_t(g)] && !holds[size_t(r)]; ++c) {
          const int l0 = label[size_t(r) * C + c];
          holds[size_t(r)] = l0 >= 0 && column[size_t(l0)] == g;
        }
      }
      int last = -1;
      for (int r = 0; r < R; ++r) {
        if (!holds[size_t(r)]) continue;
        if (last >= 0 && r - last > 1 && r - last - 1 <= vGap)
          for (int k = last + 1; k < r; ++k)
            for (int c = c0[size_t(g)]; c <= c1[size_t(g)]; ++c) out[size_t(k) * C + c] = 1;
        last = r;
      }
    }
  }
  for (int r = 0; r < R; ++r) {
    int lastC = -1, lastL = -1;
    for (int c = 0; c < C; ++c) {
      const int l = label[size_t(r) * C + c];
      if (l < 0) continue;
      if (lastL == l && c - lastC > 1 && c - lastC - 1 <= hGap)
        for (int k = lastC + 1; k < c; ++k) out[size_t(r) * C + k] = 1;
      lastC = c;
      lastL = l;
    }
  }
  // One block around: the edges of a pinned part (the vertical border of a
  // box has no texture to vote with) are not the page's either. Never step
  // horizontally across a confirmed static side pane boundary into the first
  // whole scrolling cell of the page (#2722, #2700).
  {
    std::vector<uint8_t> noCrossFromLeft, noCrossFromRight;
    paneNoCross(noCrossFromLeft, noCrossFromRight);
    const std::vector<uint8_t> core = out;
    for (int r = 0; r < R; ++r)
      for (int c = 0; c < C; ++c) {
        if (core[size_t(r) * C + c]) continue;
        bool near = false;
        for (int dr = -1; dr <= 1 && !near; ++dr)
          for (int dc = -1; dc <= 1 && !near; ++dc) {
            if (dc < 0 && noCrossFromLeft[size_t(c)]) continue;
            if (dc > 0 && noCrossFromRight[size_t(c)]) continue;
            const int rr = r + dr, cc = c + dc;
            near = rr >= 0 && rr < R && cc >= 0 && cc < C && core[size_t(rr) * C + cc];
          }
        if (near) out[size_t(r) * C + c] = 1;
      }
  }
}

void ScrollTracker::closeMask() {
  close(pinned_, closed_);
  for (size_t i = 0; i < closed_.size() && i < excl_.size(); ++i)
    if (excl_[i]) closed_[i] = 0;
  refreshLanes();
}

namespace {
// Two pixels are one colour within this much per channel. Colour, not
// brightness: in a dark window a pane, a box in it and the desktop behind the
// window are as bright as the page and of other hues.
constexpr int kStaticSame = 2;

bool nearRgb(uint32_t a, uint32_t b, int lim) {
  for (int s = 0; s < 24; s += 8)
    if (std::abs(int((a >> s) & 255u) - int((b >> s) & 255u)) > lim) return false;
  return true;
}

bool sameColour(uint32_t a, uint32_t b) { return nearRgb(a, b, kStaticSame); }

// Following a loose part (#1538): it is where it was pinned while this share
// of its textured cells shows what they showed there; it has moved to an
// offset where this share does, over at least kLooseCells cells; a few rows
// more than the page moved are looked through; below kPictureKeep of it in
// place, its picture is not refreshed (something changed in it, or covers it).
constexpr double kInPlace = 0.80;
constexpr double kLooseShare = 0.85;
constexpr int kLooseCells = 48;
constexpr int kLooseSlack = 8;
constexpr double kPictureKeep = 0.60;
// Pictures of parts that came loose kept for finish(): a page that lets go of
// its columns again and again keeps the latest.
constexpr size_t kKeptPictures = 16;
// Two plain cells are one colour within this many levels of grey: a plain
// cell is drawn the same in every frame, and a shade a few levels off the
// page's (a toolbar's background, a banner's border running through a
// margin's cell) is another colour, which loses the vote to the page's own.
constexpr int kPlainSame = 2;
// A move of the whole view goes on for at most this many placed frames that
// keep moving its way.
constexpr int kViewRunFrames = 8;
int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
}  // namespace

// Groups of the mask's connected parts that are one pinned thing: parts that
// share columns, one close above the other, or a side bar's list items with
// their edges aligned (as finish() groups them), both narrow or both wide. Returns the number of groups;
// groupOf is -1 off the mask.
int ScrollTracker::pinnedGroups(const std::vector<uint8_t>& mask, std::vector<int>& groupOf) const {
  const int C = cells_, R = blockRowCount_;
  groupOf.assign(size_t(R) * C, -1);
  struct Box {
    int r0 = 1 << 30, r1 = -1, c0 = 1 << 30, c1 = -1;
  };
  std::vector<Box> parts;
  std::vector<int> stack;
  for (int i = 0; i < R * C; ++i) {
    if (!mask[size_t(i)] || groupOf[size_t(i)] >= 0) continue;
    const int id = int(parts.size());
    parts.push_back({});
    groupOf[size_t(i)] = id;
    stack.assign(1, i);
    while (!stack.empty()) {
      const int j = stack.back();
      stack.pop_back();
      const int r = j / C, c = j % C;
      Box& b = parts.back();
      b.r0 = std::min(b.r0, r);
      b.r1 = std::max(b.r1, r);
      b.c0 = std::min(b.c0, c);
      b.c1 = std::max(b.c1, c);
      const int nb[4] = {r > 0 ? j - C : -1, r + 1 < R ? j + C : -1, c > 0 ? j - 1 : -1, c + 1 < C ? j + 1 : -1};
      for (int k : nb)
        if (k >= 0 && mask[size_t(k)] && groupOf[size_t(k)] < 0) {
          groupOf[size_t(k)] = id;
          stack.push_back(k);
        }
    }
  }
  // A part that fills far more of one block row than of the next is two
  // things that touch (a sticky header across the frame over the contents
  // and tools columns beside the page): from the row where its blocks double
  // or halve, by at least 16, the rows are a part of their own; and its
  // pieces that only the header joined are parts of their own too.
  {
    const size_t n = parts.size();
    std::vector<int> piece(groupOf.size(), -1);
    int pieces = 0;
    for (size_t i = 0; i < n; ++i) {
      int id = pieces++, prev = -1;
      for (int r = parts[i].r0; r <= parts[i].r1; ++r) {
        int count = 0;
        for (int c = parts[i].c0; c <= parts[i].c1; ++c) count += groupOf[size_t(r) * C + c] == int(i);
        if (count == 0) {
          prev = -1;
          continue;
        }
        const int more = std::max(count, prev), fewer = std::min(count, prev);
        if (prev > 0 && more >= 2 * fewer && more - fewer >= 16) id = pieces++;
        prev = count;
        for (int c = parts[i].c0; c <= parts[i].c1; ++c)
          if (groupOf[size_t(r) * C + c] == int(i)) piece[size_t(r) * C + c] = id;
      }
    }
    if (pieces > int(n)) {
      // Connected within a piece.
      parts.clear();
      std::fill(groupOf.begin(), groupOf.end(), -1);
      for (int i = 0; i < R * C; ++i) {
        if (piece[size_t(i)] < 0 || groupOf[size_t(i)] >= 0) continue;
        const int id = int(parts.size());
        parts.push_back({});
        groupOf[size_t(i)] = id;
        stack.assign(1, i);
        while (!stack.empty()) {
          const int j = stack.back();
          stack.pop_back();
          const int r = j / C, c = j % C;
          Box& b = parts.back();
          b.r0 = std::min(b.r0, r);
          b.r1 = std::max(b.r1, r);
          b.c0 = std::min(b.c0, c);
          b.c1 = std::max(b.c1, c);
          const int nb[4] = {r > 0 ? j - C : -1, r + 1 < R ? j + C : -1, c > 0 ? j - 1 : -1, c + 1 < C ? j + 1 : -1};
          for (int k : nb)
            if (k >= 0 && piece[size_t(k)] == piece[size_t(j)] && groupOf[size_t(k)] < 0) {
              groupOf[size_t(k)] = id;
              stack.push_back(k);
            }
        }
      }
    }
  }
  std::vector<int> up(parts.size());
  std::iota(up.begin(), up.end(), 0);
  const auto find = [&](int i) {
    while (up[size_t(i)] != i) i = up[size_t(i)] = up[size_t(up[size_t(i)])];
    return i;
  };
  for (size_t a = 0; a < parts.size(); ++a)
    for (size_t b = a + 1; b < parts.size(); ++b) {
      const Box& A = parts[a];
      const Box& B = parts[b];
      const int overlap = std::min(A.c1, B.c1) - std::max(A.c0, B.c0) + 1;
      const int narrower = std::min(A.c1 - A.c0, B.c1 - B.c0) + 1;
      const int gap = std::max(A.r0, B.r0) - std::min(A.r1, B.r1) - 1;
      const int wa = A.c1 - A.c0 + 1, wb = B.c1 - B.c0 + 1;
      const bool list = std::max(wa, wb) * 3 < C && (std::abs(A.c0 - B.c0) <= 2 || std::abs(A.c1 - B.c1) <= 2);
      // Never a bar across the frame with a column beside the page (the
      // browser's toolbar or a banner and a contents column): they move apart.
      const bool kind = (wa * 3 < C) == (wb * 3 < C);
      if (!kind || overlap * 2 < narrower || (gap > R / 4 && !list)) continue;
      // Nor across a bar that lies between them (MDN: the header's own
      // buttons above its toolbar across the frame, and the contents column
      // below it): the rows between them are not a gap, they are the bar's.
      bool across = false;
      if (gap > 0)
        for (size_t x = 0; x < parts.size() && !across; ++x) {
          const Box& X = parts[x];
          if (x == a || x == b || (X.c1 - X.c0 + 1) * 3 < C) continue;
          across = X.r1 >= std::min(A.r1, B.r1) + 1 && X.r0 <= std::max(A.r0, B.r0) - 1 && X.c1 >= std::max(A.c0, B.c0) &&
                   X.c0 <= std::min(A.c1, B.c1);
        }
      if (!across) up[size_t(find(int(a)))] = find(int(b));
    }
  std::vector<int> number(parts.size(), -1);
  int groups = 0;
  for (size_t i = 0; i < parts.size(); ++i)
    if (number[size_t(find(int(i)))] < 0) number[size_t(find(int(i)))] = groups++;
  for (int& g : groupOf)
    if (g >= 0) g = number[size_t(find(g))];
  return groups;
}

// The share of a loose part's textured cells that the frame shows the same,
// `s` rows below where it was pinned; those that lie outside the frame, or
// behind another part that stays on the screen (a contents column sliding up
// under the sticky header as the page's end carries it off), are not
// compared. Gives up (0) once it cannot reach `floor`.
double ScrollTracker::looseShare(const Loose& part, const Signature& cur, int s, double floor, int* compared) const {
  const unsigned tol = unsigned(opts_.cellTolerance);
  const size_t n = part.values.size();
  const long long allowed = (long long)((1.0 - floor) * double(n));
  long long agree = 0, miss = 0;
  int seen = 0;
  for (size_t k = 0; k < n; ++k) {
    const int y = part.ys[k] + s;
    if (y < 0 || y >= height_ || hiddenAt(part, y, part.cs[k])) continue;
    ++seen;
    if (absDiff(cur.cellRow(y)[part.cs[k]], part.values[k]) <= tol) {
      ++agree;
    } else if (++miss > allowed) {
      if (compared) *compared = seen;
      return 0;
    }
  }
  if (compared) *compared = seen;
  return seen ? double(agree) / seen : 0;
}

// Whether frame row y, cell c is a spot where the screen cannot show `part`:
// not its own place (a column's rectangle, a bar's blocks), not where a loose
// part lay in the last placed frame, and not the page's area there (what
// stays on the screen: a header and its plain top margin, a bar).
bool ScrollTracker::hiddenAt(const Loose& part, int y, int c) const {
  const int C = cells_, br = std::min(y / opts_.blockRows, blockRowCount_ - 1);
  const size_t i = size_t(br) * C + c;
  if (followArea_.empty()) return false;
  if ((followArea_[size_t(br) * store_->words + size_t(c >> 6)] >> (c & 63)) & 1) return false;
  if (i < ghostPrev_.size() && ghostPrev_[i]) return false;
  if (br < part.r0 || br > part.r1 || c < part.c0 || c > part.c1) return true;
  const int w = part.c1 - part.c0 + 1;
  if (w * 3 < C) return false;
  return !part.blocks[size_t(br - part.r0) * size_t(w) + size_t(c - part.c0)];
}

// The offset in [lo, hi] at which the frame shows a loose part, the best by
// share, at least kLooseShare over kLooseCells cells and minEvidenceRows rows
// of it; INT_MIN where there is none.
int ScrollTracker::findLoose(const Loose& part, const Signature& cur, int prefer, int lo, int hi) const {
  lo = std::max(lo, -height_ + 1);
  hi = std::min(hi, height_ - 1);
  int best = INT_MIN;
  double bestShare = 0;
  for (int s = lo; s <= hi; ++s) {
    int compared = 0;
    const double share = looseShare(part, cur, s, kLooseShare, &compared);
    // An equal share (a list of equal items a period apart) goes to the
    // offset nearest the expected one, not to the order of the search.
    if (share < kLooseShare || compared < kLooseCells || share < bestShare ||
        (share == bestShare && (best == INT_MIN || std::abs(s - prefer) >= std::abs(best - prefer))))
      continue;
    // Rows of it in the frame: enough of the part to tell its place (its
    // samples go cell by cell, so a row is counted once however many cells
    // of it there are).
    int rows = 0;
    std::vector<uint8_t> seen(size_t(height_), 0);
    for (size_t k = 0; k < part.ys.size(); ++k) {
      const int y = part.ys[k] + s;
      if (y < 0 || y >= height_ || seen[size_t(y)] || hiddenAt(part, y, part.cs[k])) continue;
      seen[size_t(y)] = 1;
      ++rows;
    }
    if (rows < opts_.minEvidenceRows) continue;
    best = s;
    bestShare = share;
  }
  return best;
}

// The blocks a loose part lies over in the frame, now: a narrow one (a side
// bar's list, under a third of the width) its whole rectangle, also the rows
// between its learned items that steps over half the frame never showed twice.
void ScrollTracker::markLoose(const Loose& part) {
  const int C = cells_, R = opts_.blockRows, Rb = blockRowCount_;
  const int w = part.c1 - part.c0 + 1;
  const bool column = w * 3 < C;
  for (int br = part.r0; br <= part.r1; ++br)
    for (int c = part.c0; c <= part.c1; ++c) {
      if (!column && !part.blocks[size_t(br - part.r0) * w + (c - part.c0)]) continue;
      const int y0 = br * R + part.shift, y1 = std::min(br * R + R, height_) - 1 + part.shift;
      if (y1 < 0 || y0 >= height_) continue;
      for (int b = std::max(0, floorDiv(y0, R)); b <= std::min(Rb - 1, floorDiv(y1, R)); ++b) ghost_[size_t(b) * C + c] = 1;
    }
}

// Before a placed frame is learned from and composed: the pinned parts that
// came loose since the last placed frame, and where the loose ones are now.
void ScrollTracker::followPinned(const Signature& cur, const Signature& ref, int d) {
  const int C = cells_, R = opts_.blockRows, H = height_;
  // Where a part can be seen (hiddenAt): the page's area and where the loose
  // parts lay, as the last placed frame left them.
  pageArea(followArea_);
  ghostPrev_ = ghost_;
  const std::vector<uint8_t>& ghostBefore = ghostPrev_;
  std::fill(ghost_.begin(), ghost_.end(), 0);
  viewMoved_ = false;
  bool maskChanged = false;
  // The loose parts: they move with the page at most, from where they were.
  for (size_t k = 0; k < loose_.size();) {
    Loose& part = loose_[k];
    const int s = findLoose(part, cur, part.shift - d, std::min(part.shift, part.shift - d) - kLooseSlack,
                            std::max(part.shift, part.shift - d) + kLooseSlack);
    const bool topSticky = part.r0 * opts_.blockRows * 2 < H;
    if (s == INT_MIN || (s != 0 && (topSticky ? s > 0 : s < 0))) {  // gone, no longer the same, or back past its pinned place
      loose_.erase(loose_.begin() + std::ptrdiff_t(k));
      continue;
    }
    if (s == 0) {  // stopped where it was pinned: pinned again
      const int w = part.c1 - part.c0 + 1;
      for (int br = part.r0; br <= part.r1; ++br)
        for (int c = part.c0; c <= part.c1; ++c) {
          const size_t i = size_t(br) * C + c;
          if (!part.blocks[size_t(br - part.r0) * w + (c - part.c0)] || excl_[i]) continue;
          pinned_[i] = 1;
          stayed_[i] = uint8_t(opts_.pinAfterSteps);
        }
      maskChanged = true;
      loose_.erase(loose_.begin() + std::ptrdiff_t(k));
      continue;
    }
    // A loose part that stops moving while the page keeps scrolling has stuck
    // again at a new row (a header whose top banner scrolled off). Re-pin only
    // the shifted blocks whose textured cells still match there and let go of
    // the rest of its old footprint so ghost_ never stays frozen over the page.
    if (d != 0) {
      if (std::abs(s - part.stillAnchor) <= 1) {
        ++part.stillSteps;
        part.stillScroll += d;
      } else {
        part.stillAnchor = s;
        part.stillSteps = 0;
        part.stillScroll = 0;
      }
      if (part.stillSteps >= opts_.pinAfterSteps && std::abs(part.stillScroll) >= 2 * R) {
        const unsigned tol = unsigned(opts_.cellTolerance);
        const int Rb = blockRowCount_;
        std::vector<int> blkTotal(size_t(Rb) * size_t(C), 0), blkAgree(size_t(Rb) * size_t(C), 0);
        for (size_t q = 0; q < part.ys.size(); ++q) {
          const int y = part.ys[q] + s;
          if (y < 0 || y >= H) continue;
          const size_t bi = size_t(std::min(y / R, Rb - 1)) * size_t(C) + size_t(part.cs[q]);
          ++blkTotal[bi];
          if (absDiff(cur.cellRow(y)[part.cs[q]], part.values[q]) <= tol) ++blkAgree[bi];
        }
        for (size_t i = 0; i < blkTotal.size(); ++i) {
          if (blkTotal[i] == 0 || excl_[i] || blkAgree[i] * 10 < blkTotal[i] * 8) continue;
          pinned_[i] = 1;
          stayed_[i] = uint8_t(opts_.pinAfterSteps);
          picAt_[i] = 0;
        }
        maskChanged = true;
        loose_.erase(loose_.begin() + std::ptrdiff_t(k));
        continue;
      }
    }
    part.shift = s;
    markLoose(part);
    ++k;
  }
  // The pinned parts: still where they were pinned, or come loose. Their
  // pictures are of the blocks that are pinned themselves (not the holes and
  // the edge the closed mask adds: the page beside a part moves on), and a
  // part comes loose only from where the last placed frame showed it.
  bool anyClosed = false;
  for (uint8_t v : closed_) anyClosed |= v != 0;
  if (anyClosed) {
    const uint32_t last = frameSerial_, now = frameSerial_ + 1;
    std::vector<int> groupOf;
    const int groups = pinnedGroups(closed_, groupOf);
    std::vector<Loose> found(static_cast<size_t>(groups));
    for (Loose& g : found) {
      g.r0 = g.c0 = 1 << 30;
      g.r1 = g.c1 = -1;
    }
    for (size_t i = 0; i < groupOf.size(); ++i) {
      const int g = groupOf[i];
      if (g < 0) continue;
      Loose& part = found[size_t(g)];
      const int br = int(i) / C, c = int(i) % C;
      part.r0 = std::min(part.r0, br);
      part.r1 = std::max(part.r1, br);
      part.c0 = std::min(part.c0, c);
      part.c1 = std::max(part.c1, c);
      // Pinned since the last pair: the last placed frame shows it where it is pinned.
      if (pinned_[i] && !picAt_[i]) {
        picAt_[i] = last;
        for (int y = br * R; y < std::min(H, (br + 1) * R); ++y) {
          pinPic_[size_t(y) * C + c] = ref.cellRow(y)[c];
          pinTex_[size_t(y) * C + c] = uint8_t(ref.cellTexRow(y)[c] != 0);
        }
      }
    }
    // Where each part that can be followed is: 0 in place, the offset it
    // moved to, or INT_MIN (cannot tell).
    std::vector<int> shiftOf(static_cast<size_t>(groups), INT_MIN);
    // Found only further than the page moved: it can only have moved with the whole view.
    std::vector<int> viewOnly(static_cast<size_t>(groups), INT_MIN);
    std::vector<uint8_t> followable(static_cast<size_t>(groups), 0);
    for (int g = 0; g < groups; ++g) {
      Loose& part = found[size_t(g)];
      const int w = part.c1 - part.c0 + 1;
      part.blocks.assign(size_t(part.r1 - part.r0 + 1) * w, 0);
      size_t stale = 0;
      for (int br = part.r0; br <= part.r1; ++br)
        for (int c = part.c0; c <= part.c1; ++c) {
          const size_t i = size_t(br) * C + c;
          if (groupOf[i] != g) continue;
          part.blocks[size_t(br - part.r0) * w + (c - part.c0)] = 1;
          if (!pinned_[i] || !picAt_[i]) continue;
          for (int y = br * R; y < std::min(H, (br + 1) * R); ++y)
            if (pinTex_[size_t(y) * C + c]) {
              part.ys.push_back(y);
              part.cs.push_back(c);
              part.values.push_back(pinPic_[size_t(y) * C + c]);
              stale += picAt_[i] != last;
            }
        }
      if (int(part.values.size()) < kLooseCells) continue;  // too little of it to follow
      followable[size_t(g)] = 1;
      int compared = 0;
      const double here = looseShare(part, cur, 0, 0.0, &compared);
      int s = INT_MIN;
      if (here < kInPlace && 10 * stale <= part.values.size()) {
        s = findLoose(part, cur, -d, std::min(0, -d) - kLooseSlack, std::max(0, -d) + kLooseSlack);
        // Not within the page's move: perhaps the whole view moved (below).
        if (s == INT_MIN) {
          const int wide = findLoose(part, cur, -d, -H / 4, H / 4);
          if (wide != INT_MIN && wide != 0) viewOnly[size_t(g)] = wide;
        }
      }
      if (s == INT_MIN || s == 0) {
        // Where it was pinned: its picture as the frame shows it now (a
        // contents column's highlighted entry moves on).
        if (here >= kPictureKeep)
          for (int br = part.r0; br <= part.r1; ++br)
            for (int c = part.c0; c <= part.c1; ++c) {
              const size_t i = size_t(br) * C + c;
              if (groupOf[i] != g || !pinned_[i]) continue;
              picAt_[i] = now;
              for (int y = br * R; y < std::min(H, (br + 1) * R); ++y) {
                pinPic_[size_t(y) * C + c] = cur.cellRow(y)[c];
                pinTex_[size_t(y) * C + c] = uint8_t(cur.cellTexRow(y)[c] != 0);
              }
            }
        if (here >= kInPlace) shiftOf[size_t(g)] = 0;
        continue;
      }
      shiftOf[size_t(g)] = s;
    }
    // Every part that can be followed moved by one offset in one frame: the
    // browser's view moved (an information bar opened above the page and
    // pushed it down, fixed parts and all: Firefox's DRM bar on the Al
    // Jazeera article). Nothing came loose: where they lie now they are not
    // the page in this frame, and they stay pinned (learned again where they
    // stand from now on).
    // A bar across the frame (a header, a banner: two thirds of its width or
    // more) is among the parts that moved: side columns that let go together
    // where their column ends, however wide, move with the page as the view
    // does, and are no view move.
    const auto barPart = [&](int g) { return (found[size_t(g)].c1 - found[size_t(g)].c0 + 1) * 3 >= 2 * C; };
    int moved = 0, still = 0, common = INT_MIN;
    bool same = true, barMoved = false;
    for (int g = 0; g < groups; ++g) {
      if (!followable[size_t(g)]) continue;
      const int s = shiftOf[size_t(g)] != INT_MIN ? shiftOf[size_t(g)] : viewOnly[size_t(g)];
      if (s == INT_MIN || s == 0) {
        still += s == 0;
        continue;
      }
      ++moved;
      barMoved |= barPart(g);
      if (common == INT_MIN) common = s;
      same &= std::abs(s - common) <= 1;
    }
    // Or, frame to frame: more parts moved with the page by its step in this
    // pair than stayed where the last frame showed them, and none is in place
    // by its picture. An information bar that opens in steps moves the view
    // again before the parts' pictures are known where they stand now (the
    // second step of Firefox's DRM bar, whose sub-navigation would otherwise
    // pass for the page moving); what sticks to the bottom of the view stays.
    // A column that comes loose at its end moves alone: the header stays.
    int pairMoved = 0, pairStill = 0;
    bool pairBarMoved = false;
    if (d != 0) {
      const unsigned tol = unsigned(opts_.cellTolerance);
      for (int g = 0; g < groups; ++g) {
        if (!followable[size_t(g)]) continue;
        const Loose& part = found[size_t(g)];
        int stay = 0, withPage = 0, n = 0;
        for (int br = part.r0; br <= part.r1; ++br)
          for (int c = part.c0; c <= part.c1; ++c) {
            const size_t i = size_t(br) * C + c;
            if (groupOf[i] != g || !pinned_[i]) continue;
            for (int y = br * R; y < std::min(H, (br + 1) * R); ++y) {
              if (!cur.cellTexRow(y)[c]) continue;
              ++n;
              const uint16_t a = cur.cellRow(y)[c];
              if (absDiff(a, ref.cellRow(y)[c]) <= tol) ++stay;
              else if (y + d >= 0 && y + d < H && absDiff(a, ref.cellRow(y + d)[c]) <= tol) ++withPage;
            }
          }
        if (n < kLooseCells) continue;
        if (double(stay) >= kInPlace * n) {
          ++pairStill;
        } else if (withPage >= kLooseCells && double(withPage) >= kLooseShare * double(n - stay)) {
          ++pairMoved;
          pairBarMoved |= barPart(g);
        }
      }
    }
    bool viewMoved = (moved >= 2 && same && still == 0 && barMoved) ||
                     (pairMoved >= 2 && pairMoved > pairStill && still == 0 && pairBarMoved);
    // The view's move goes on while the frames keep moving its way (the bar's
    // opening eases out over a few frames of a pixel or two, too little to
    // tell apart), up to kViewRunFrames frames, while most of the parts are
    // still away from where they were pinned: no frame of it is the page
    // scrolling. Only a move against the way the page was scrolling goes on
    // (a bar opening above the page pushes it down while it scrolls up the
    // screen); one the same way cannot be told from the scrolling itself.
    int followed = 0;
    for (int g = 0; g < groups; ++g) followed += followable[size_t(g)];
    const int way = d > 0 ? 1 : -1;
    if (viewMoved) {
      if (viewRun_ == way || (lastMove_ != 0 && (lastMove_ > 0 ? 1 : -1) != way)) {
        viewRun_ = way;
        viewRunFrames_ = 0;
      }
    } else if (viewRun_ != 0 && d != 0 && way == viewRun_ && 2 * still < followed && ++viewRunFrames_ <= kViewRunFrames) {
      viewMoved = true;
    } else {
      viewRun_ = 0;
    }
    viewMoved_ = viewMoved;
    if (viewMoved) {  // its bars are at other rows now
      veils_.clear();
      bars_.clear();
      heldHits_.clear();
      start_ = Start{};
    }
    for (int g = 0; g < groups; ++g) {
      const int s = viewMoved && shiftOf[size_t(g)] == INT_MIN ? viewOnly[size_t(g)] : shiftOf[size_t(g)];
      if (s == INT_MIN || s == 0) continue;
      Loose& part = found[size_t(g)];
      if (viewMoved) {
        part.shift = s;
        markLoose(part);
        continue;
      }
      // Come loose: no longer pinned; drawn once by finish where it was.
      for (int br = part.r0; br <= part.r1; ++br)
        for (int c = part.c0; c <= part.c1; ++c) {
          const size_t i = size_t(br) * C + c;
          if (groupOf[i] != g) continue;
          pinned_[i] = stayed_[i] = thinStayed_[i] = weakHold_[i] = wandering_[i] = wanderingPage_[i] =
              wanderingEdge_[i] = 0;
          wanderingMinPos_[i] = wanderingMaxPos_[i] = wanderingEdgePos_[i] = 0;
          picAt_[i] = 0;
          blocked_[i] = 0;
          released_[i] = 1;
        }
      maskChanged = true;
      // Back where the page lays it out: a part that sticks at the top lies
      // lower there (the page scrolled back up to its start), one that sticks
      // at the bottom higher. That is the page, as the page shows it; only
      // the other way (its column ended under it) it is not.
      const bool topSticky = part.r0 * R * 2 < H;
      if (topSticky ? s > 0 : s < 0) continue;
      part.shift = s;
      part.stillAnchor = s;
      markLoose(part);
      // Its picture, for finish() to find where the first or the last screen shows it.
      if (releasedPics_.size() >= kKeptPictures) releasedPics_.erase(releasedPics_.begin());
      releasedPics_.push_back(part);
      loose_.push_back(std::move(part));
    }
  }
  if (maskChanged) closeMask();
  else if (ghost_ != ghostBefore) refreshLanes();
}

// The lanes that never vote: the closed mask, the excluded rectangle and what
// a loose part lies over, per cell and per band (a band with any such cell in
// the block row).
void ScrollTracker::refreshLanes() {
  const int C = cells_, R = blockRowCount_;
  closed16_.assign(closed_.begin(), closed_.end());
  for (size_t i = 0; i < closed16_.size() && i < excl_.size(); ++i) closed16_[i] = uint16_t(closed16_[i] | excl_[i]);
  for (size_t i = 0; i < closed16_.size() && i < ghost_.size(); ++i) closed16_[i] = uint16_t(closed16_[i] | ghost_[i]);
  const int B = int(bandLo_.size()) - 1;
  bandPinned16_.assign(size_t(R) * B, 0);
  for (int r = 0; r < R; ++r)
    for (int k = 0; k < B; ++k)
      for (int c = bandLo_[size_t(k)]; c < bandLo_[size_t(k) + 1]; ++c)
        if (closed16_[size_t(r) * C + c]) {
          bandPinned16_[size_t(r) * B + k] = 1;
          break;
        }
}

void ScrollTracker::setExcluded(TrackerRect rect) {
  // A provisional frame must not vouch for rows it could not see.
  if (rect.x != excludedRect_.x || rect.y != excludedRect_.y || rect.w != excludedRect_.w || rect.h != excludedRect_.h)
    pendingRecovery_ = false;
  excludedRect_ = rect;
  if (cells_ > 0) applyExcluded();
}

// The excluded rectangle in blocks (rounded out), and what follows from it:
// nothing learned there, nothing pinned there, the lanes, and the frame rows
// that count for the extent.
void ScrollTracker::applyExcluded() {
  const int C = cells_, R = blockRowCount_, P = opts_.cellPx, BR = opts_.blockRows, words = (C + 63) / 64;
  excl_.assign(size_t(R) * C, 0);
  exclLane16_.assign(size_t(R) * C, 0);
  exclWords_.assign(size_t(R) * words, 0);
  effTop_ = 0;
  effBottom_ = height_;
  const TrackerRect& e = excludedRect_;
  if (!e.empty()) {
    // In 64 bits: x + w of a rectangle given in ints may not fit in one.
    const auto out = [](long long v, long long unit, int n) { return int(std::clamp<long long>(v / unit, 0, n)); };
    const int c0 = out(e.x, P, C), c1 = out((long long)e.x + e.w + P - 1, P, C);
    const int r0 = out(e.y, BR, R), r1 = out((long long)e.y + e.h + BR - 1, BR, R);
    for (int r = r0; r < r1; ++r)
      for (int c = c0; c < c1; ++c) {
        excl_[size_t(r) * C + c] = 1;
        exclLane16_[size_t(r) * C + c] = 1;
        exclWords_[size_t(r) * words + size_t(c >> 6)] |= 1ull << (c & 63);
      }
    if (c0 == 0 && c1 == C && r0 < r1) {
      // Rows covered across the whole width at either end are not the page's.
      if (r0 == 0) effTop_ = std::min(height_, r1 * BR);
      if (r1 == R) effBottom_ = std::max(0, r0 * BR);
      if (effBottom_ <= effTop_) {
        effTop_ = 0;
        effBottom_ = height_;
      }
    }
  }
  for (size_t i = 0; i < excl_.size(); ++i)
    if (excl_[i]) {
      pinned_[i] = stayed_[i] = thinStayed_[i] = weakHold_[i] = wandering_[i] = everWandering_[i] =
          wanderingPage_[i] = wanderingEdge_[i] = stillNow_[i] = 0;
      wanderingMinPos_[i] = wanderingMaxPos_[i] = wanderingEdgePos_[i] = 0;
      if (i < picAt_.size()) picAt_[i] = 0;
    }
  closeMask();
}

// The topmost and the bottommost frames are kept for what is pinned, which
// is in the image once, as they show it. While the mask is young the whole
// frame is kept; afterwards only its blocks that are pinned or stood still
// (a frame copy per frame of a 60 Hz stream would cost more than the rest).
void ScrollTracker::keepCopy(const FrameView& f, const Signature& cur, FrameCopy& copy, long long pos, bool all,
                             int fromRow) {
  const int C = cells_, R = blockRowCount_, P = opts_.cellPx, BR = opts_.blockRows;
  copy.px.resize(size_t(width_) * height_ * 4);
  copy.tag.resize(size_t(R) * C, 0);
  copy.beyond.resize(size_t(R) * C, 0);
  ++copy.serial;
  copy.pos = pos;
  copy.bgCell = activeBgCell_;
  copy.bgSwitched = pageSwitched_;
  if (all) {
    for (int y = 0; y < height_; ++y) std::memcpy(&copy.px[size_t(y) * width_ * 4], f.row(y), size_t(width_) * 4);
    copy.bands.resize(size_t(height_) * size_t(cur.bands));
    for (int y = 0; y < height_; ++y)
      std::memcpy(&copy.bands[size_t(y) * size_t(cur.bands)], cur.bandRow(y), size_t(cur.bands) * sizeof(uint16_t));
    std::fill(copy.tag.begin(), copy.tag.end(), copy.serial);
    // What the excluded rectangle covers is never drawn from a copy, nor
    // where a loose part lies.
    for (size_t i = 0; i < copy.tag.size() && i < excl_.size(); ++i)
      if (excl_[i] || ghost_[i]) copy.tag[i] = 0;
    copy.syncedAt = frameSerial_;
    copy.excl = excl_;
    return;
  }
  // The columns that may turn out to be static or a persistent non-page pane
  // (drawStaticColumns) are kept whole: every block of them when the copy
  // missed a placed frame, else only the blocks that changed since the frame
  // placed before. Row by row, runs of neighbouring cells at once.
  {
    const bool current = copy.syncedAt != 0 && copy.syncedAt + 1 == frameSerial_;
    for (int r = 0; r < R; ++r) {
      const uint8_t* changed = &changedNow_[size_t(r) * C];
      for (const auto& [first, past] : watchRuns_)
        for (int c = first; c < past;) {
          if (current && !changed[c]) {
            ++c;
            continue;
          }
          int e = c + 1;
          while (e < past && (!current || changed[e])) ++e;
          const int x0 = c * P, x1 = std::min(width_, e * P);
          for (int y = r * BR; y < std::min(height_, (r + 1) * BR); ++y)
            std::memcpy(&copy.px[(size_t(y) * width_ + x0) * 4], f.row(y) + size_t(x0) * 4, size_t(x1 - x0) * 4);
          c = e;
        }
      // And the cell on either side of a run, whole: a pane's edge seldom
      // falls on a cell's, and drawStaticColumns looks for it there.
      for (const auto& [first, past] : watchRuns_)
        for (const int c : {first - 1, past}) {
          if (c < 0 || c >= C) continue;
          const int x0 = c * P, x1 = std::min(width_, x0 + P);
          for (int y = r * BR; y < std::min(height_, (r + 1) * BR); ++y)
            std::memcpy(&copy.px[(size_t(y) * width_ + x0) * 4], f.row(y) + size_t(x0) * 4, size_t(x1 - x0) * 4);
        }
    }
    // Always keep cell 0 fresh so finish() can restore page-side sub-pixels of
    // a blocked left-edge dynamic cell (#3257).
    if (C > 0) {
      const int x1 = std::min(width_, P);
      for (int y = 0; y < height_; ++y)
        std::memcpy(&copy.px[size_t(y) * width_ * 4], f.row(y), size_t(x1) * 4);
    }
    copy.syncedAt = frameSerial_;
    copy.excl = excl_;
  }
  // The rows of the screen the page never moved through, whole: above its
  // first row for the topmost frame, under its last for the bottommost (what
  // the image's two ends show beyond the page: a title bar, an input bar, the
  // window's edge). Few rows, or none where the page fills the region; not
  // while they are more than a quarter of the frame (the page has not been
  // proved over its whole height yet: a copy of half the frame for every
  // frame would cost more than the rest).
  {
    int g0 = 0, g1 = R - 1;
    while (g0 < R && !pageRows_[size_t(g0)]) ++g0;
    while (g1 >= 0 && !pageRows_[size_t(g1)]) --g1;
    const bool topSide = &copy == &topCopy_;
    const bool few = g0 <= g1 && 4 * (topSide ? g0 : R - 1 - g1) <= R;
    // With the page's own first or last block row where such rows lie beyond
    // it: a bar's first or last rows may be in that block, and get no vote
    // there (strictRows).
    const int from = topSide ? 0 : g1 + (g1 < R - 1 ? 0 : 1), to = topSide ? g0 + (g0 > 0 ? 1 : 0) : R;
    for (int r = from; few && r < to; ++r) {
      for (int y = r * BR; y < std::min(height_, (r + 1) * BR); ++y)
        std::memcpy(&copy.px[size_t(y) * width_ * 4], f.row(y), size_t(width_) * 4);
      for (int c = 0; c < C; ++c)
        if (!excl_[size_t(r) * C + c] && !ghost_[size_t(r) * C + c]) copy.beyond[size_t(r) * C + c] = copy.serial;
    }
  }
  copy.bands.clear();
  const bool bottomSide = &copy == &bottomCopy_;
  const auto hasBottomClosed = [&](int r, int c) {
    // Keep a weakHold_ top border in bottomCopy_ when a pinned bar sits at or
    // just below it (a page-coloured bottom composer), never for a sticky
    // sidebar's bottom border above empty space.
    for (int rr = r; rr <= std::min(R - 1, r + 4); ++rr)
      if (closed_[size_t(rr) * C + size_t(c)]) return true;
    int rowClosed = 0;
    for (int rr = r; rr <= std::min(R - 1, r + 4); ++rr)
      for (int cc = 0; cc < C; ++cc) rowClosed += closed_[size_t(rr) * C + size_t(cc)] != 0;
    bool aboveClosed = false;
    for (int rr = std::max(0, r - 4); rr < r && !aboveClosed; ++rr)
      aboveClosed = closed_[size_t(rr) * C + size_t(c)] != 0;
    return !aboveClosed && rowClosed >= 4;
  };
  const auto keepBlk = [&](int r, int c) {
    const size_t bi = size_t(r) * C + size_t(c);
    return blocked_[bi] && !excl_[bi] && !ghost_[bi] &&
           !(bottomSide && weakHold_[bi] && !closed_[bi] && !stillNow_[bi] && !hasBottomClosed(r, c));
  };
  for (int r = std::max(0, fromRow) / BR; r < R; ++r)
    for (int c = 0; c < C;) {
      const size_t bi = size_t(r) * C + c;
      if (!keepBlk(r, c)) {
        if (ghost_[bi]) copy.tag[bi] = 0;
        ++c;
        continue;
      }
      int e = c;
      while (e < C && keepBlk(r, e)) copy.tag[size_t(r) * C + e++] = copy.serial;
      const int x0 = c * P, x1 = std::min(width_, e * P);
      for (int y = r * BR; y < std::min(height_, (r + 1) * BR); ++y)
        std::memcpy(&copy.px[(size_t(y) * width_ + x0) * 4], f.row(y) + size_t(x0) * 4, size_t(x1 - x0) * 4);
      c = e;
    }
}

// Per block row, the cells a frame does not offer (pinned, or stood still in
// the last pair), as words.
void ScrollTracker::blockedWords(std::vector<uint64_t>& out) const {
  const int C = cells_, words = store_->words;
  out.assign(size_t(blockRowCount_) * words, 0);
  for (int br = 0; br < blockRowCount_; ++br) {
    const uint8_t* row = &blocked_[size_t(br) * C];
    const uint8_t* loose = &ghost_[size_t(br) * C];
    uint64_t* w = &out[size_t(br) * words];
    for (int c = 0; c < C; ++c) w[c >> 6] |= uint64_t((row[c] | loose[c]) != 0) << (c & 63);
    if (!exclWords_.empty())
      for (int k = 0; k < words; ++k) w[k] |= exclWords_[size_t(br) * words + size_t(k)];
  }
}

// Writes the cells of `mask` (words) of page row p from a frame row, at
// `level` (1: seen once, 2: two frames agreed), and keeps the row's band
// signature where the frame showed the band clear.
void ScrollTracker::writeCells(long long p, const uint8_t* row, const uint16_t* bands, const uint16_t* tex,
                               const uint64_t* mask, int level, const uint64_t* blocked) {
  const int C = cells_, P = opts_.cellPx, words = store_->words, B = int(bandLo_.size()) - 1;
  const size_t at = size_t(p - store_->origin) * words;
  // Spans of consecutive cells, found word by word.
  int start = -1, end = -1;
  const auto flush = [&] {
    if (start < 0) return;
    const int x0 = start * P, x1 = std::min(width_, end * P);
    canvas_.writeSpan(p, x0, x1, row + size_t(x0) * 4);
    start = -1;
  };
  for (int w = 0; w < words; ++w) {
    store_->prov[at + size_t(w)] |= mask[w];
    if (level >= 2) store_->ver[at + size_t(w)] |= mask[w];
    uint64_t bits = mask[w];
    while (bits) {
      const int c = w * 64 + std::countr_zero(bits);
      bits &= bits - 1;
      if (c != end) {
        flush();
        start = c;
      }
      end = c + 1;
    }
  }
  flush();
  (void)C;
  uint16_t* sb = store_->bandRow(p);
  uint16_t* sv = store_->validRow(p);
  uint16_t* st = store_->texRow(p);
  for (int k = 0; k < B; ++k) {
    if (store_->isDyn(p, k)) continue;
    if (sv[k] && level < 2) continue;
    // Clear when none of the band's cells is blocked: test its words.
    const int lo = bandLo_[size_t(k)], hi = bandLo_[size_t(k) + 1];
    bool clear = true;
    for (int c = lo; c < hi && clear;) {
      const int w = c >> 6, upto = std::min(hi, (w + 1) * 64);
      const uint64_t range = (upto - c >= 64 ? ~0ull : ((1ull << (upto - c)) - 1)) << (c & 63);
      clear = !(blocked[w] & range);
      c = upto;
    }
    if (!clear) continue;
    sb[k] = bands[k];
    st[k] = tex[k];
    sv[k] = 1;
  }
}

// What the frame shows goes into the image only where it is the page (#1538):
// a cell proved to move with the page is written at once (verified); a cell
// seen once waits for the next placed frame and is written as seen
// (provisional) only where that pair does not find it standing still and the
// screen shows the page there; a plain cell is a vote for its colour, taken by
// finish() where nothing better was written. What stays on the screen is
// never written from a frame: finish() draws it once.
void ScrollTracker::compose(const FrameView& f, const Signature& cur, const Signature* ref, int d, long long pos,
                            TrackResult& r) {
  const int H = height_, C = cells_;
  const long long cap = opts_.maxOutputRows;
  const long long top0 = top_, bot0 = bottom_;
  // The image's extent before this frame (flushPending, when finishing).
  extentLo0_ = hasFrame_ ? top0 : pos;
  extentHi0_ = hasFrame_ ? bot0 : pos;
  // The frame's rows that count for the extent: not those the excluded
  // rectangle covers across the whole width at its top or bottom. A frame of
  // a move of the whole view shows no new rows of the page above (a bar
  // opened there), only below where the view moved up (a bar above the page
  // closed and uncovered the page's next rows), for the cap as for the image.
  long long fTop = pos + effTop_, fBottom = pos + effBottom_;
  if (viewMoved_ && hasFrame_) {
    fTop = std::max(fTop, top0);
    if (d <= 0) fBottom = std::min(fBottom, std::max(fTop, bot0));
  }
  long long lo = hasFrame_ ? std::min(top_, fTop) : fTop, hi = hasFrame_ ? std::max(bottom_, fBottom) : fBottom;
  // The cap: rows outside [allowLo_, allowHi_) are not written.
  if (!hasFrame_) {
    allowLo_ = fTop;
    allowHi_ = fTop + cap;
  }
  if (hi - lo > cap) {
    capped_ = true;
    if (fBottom > bot0 && hasFrame_) {
      allowLo_ = top0;
      allowHi_ = top0 + cap;
    } else if (fTop < top0 && hasFrame_) {
      allowHi_ = bot0;
      allowLo_ = bot0 - cap;
    }
  } else {
    allowLo_ = hi - cap;
    allowHi_ = lo + cap;
  }
  store_->ensure(std::max(allowLo_, pos), std::min(allowHi_, pos + H));
  for (long long p = std::max(allowLo_, fTop); p < std::min(allowHi_, fBottom); ++p) store_->shown[size_t(p - store_->origin)] = 1;
  const int words = store_->words;
  std::vector<uint64_t> blocked;
  blockedWords(blocked);
  const int retBr =
      returningTopRows_ > 0 ? std::min(blockRowCount_, (returningTopRows_ + opts_.blockRows - 1) / opts_.blockRows) : 0;
  // Where no frame proves anything: the excluded rectangle and a loose part.
  std::vector<uint64_t> veto(size_t(blockRowCount_) * size_t(words), 0);
  for (int br = 0; br < blockRowCount_; ++br)
    for (int c = 0; c < C; ++c)
      if (excl_[size_t(br) * C + c] || ghost_[size_t(br) * C + c]) veto[size_t(br) * words + size_t(c >> 6)] |= 1ull << (c & 63);
  std::vector<uint64_t> full(static_cast<size_t>(words), ~0ull), mask(static_cast<size_t>(words)),
      proved(static_cast<size_t>(words));
  if (C % 64) full[size_t(words - 1)] = (1ull << (C % 64)) - 1;
  const unsigned tol = unsigned(opts_.cellTolerance);
  // 1. Proved (#1538): a cell this frame shows where the last placed frame
  //    showed it, moved by the page's step, and not as that frame showed the
  //    same spot of the screen. Only the page does that: what stays on the
  //    screen (a header, a banner, a column that sticks, the browser's own
  //    bar) shows the same where it was, and a plain cell (white space, a
  //    banner's flat inside) looks the same either way, so neither proves
  //    anything. A proved cell is written, over anything weaker; the blocks
  //    of the screen it was proved in are the page's area (pageArea).
  //    A cell with texture that the pair shows the same both ways is the
  //    page repeating at the step's distance (a table of equal rows) or
  //    something that stays put: written too, as before (not while the mask
  //    is young: it waits with the frame's other cells). Neither ever from a
  //    spot learned to be pinned or standing still. A plain cell is left to
  //    the vote.
  std::vector<uint64_t> veiled, veiledBlk;
  const bool youngMask = learnedSteps_ <= 2 * opts_.pinAfterSteps;
  gave_.assign(size_t(H) * size_t(words), 0);
  // A frame in which the whole view moved (an information bar opened above
  // the page) shows nothing the last one did not: the page did not scroll,
  // and what stays on the screen moved with it. Nothing is written from it.
  if (ref && d != 0 && !viewMoved_) {
    // The rows of the screen that are not the same in every frame
    // (pageRows_): a block row in which two cells or more look otherwise than
    // the last placed frame showed them at the same place, by brightness or
    // by colour, outside the excluded rectangle as it lay in either frame (the
    // bar moved away shows what it covered). Only the rows not known yet are
    // looked at: soon none on a page that fills the region, and a bar's few
    // rows for good.
    for (int br = 0; br < blockRowCount_; ++br) {
      if (pageRows_[size_t(br)]) continue;
      int changed = 0;
      for (int y = br * opts_.blockRows; changed < 2 && y < std::min(H, (br + 1) * opts_.blockRows); ++y) {
        const uint16_t* a = cur.cellRow(y);
        const uint16_t* b = ref->cellRow(y);
        const uint32_t* sa = cur.sampleRow(y);
        const uint32_t* sb = ref->sampleRow(y);
        for (int c = 0; changed < 2 && c < C; ++c)
          changed += !excl_[size_t(br) * C + c] && !exclRef_[size_t(br) * C + c] &&
                     (absDiff(a[c], b[c]) > tol || !sameColour(sa[c], sb[c]));
      }
      if (changed >= 2) pageRows_[size_t(br)] = 1;
    }
    // A cell moves with the page only with its block: where most of a
    // block's textured cells do not show what the last frame showed the
    // step away (a sticky header that has just appeared over the page),
    // the one that does by chance (its text a shade off the page's there)
    // proves nothing.
    std::vector<uint64_t> lone(size_t(blockRowCount_) * words, 0);
    {
      std::vector<int16_t> lead(size_t(blockRowCount_) * C, 0);
      for (int y = std::max(0, -d); y < std::min(H, H - d); ++y) {
        const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
        const uint16_t* a = cur.cellRow(y);
        const uint16_t* b = ref->cellRow(y + d);
        const uint16_t* ta = cur.cellTexRow(y);
        const uint16_t* tb = ref->cellTexRow(y + d);
        int16_t* l = &lead[size_t(brow) * C];
        for (int c = 0; c < C; ++c)
          if (ta[c] || tb[c]) l[c] = int16_t(l[c] + (absDiff(a[c], b[c]) <= tol ? 1 : -1));
      }
      for (int br = 0; br < blockRowCount_; ++br)
        for (int c = 0; c < C; ++c)
          if (lead[size_t(br) * C + c] < 0) lone[size_t(br) * words + size_t(c >> 6)] |= 1ull << (c & 63);
    }
    std::vector<uint64_t> dynWords(static_cast<size_t>(words), 0);
    std::vector<uint64_t> blockProved(size_t(blockRowCount_) * size_t(words), 0);
    const int B = cur.bands;
    for (int y = std::max(0, -d); y < std::min(H, H - d); ++y) {
      const long long p = pos + y;
      if (p < allowLo_ || p >= allowHi_) continue;
      const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
      if (brow < retBr) continue;
      const int bref = std::min((y + d) / opts_.blockRows, blockRowCount_ - 1);
      const size_t at = size_t(p - store_->origin) * words;
      const uint64_t* vc = &veto[size_t(brow) * words];
      const uint64_t* vr = &veto[size_t(bref) * words];
      const uint64_t* blk = &blocked[size_t(brow) * words];
      const uint64_t* blkRef = &blocked[size_t(bref) * words];
      bool rowHasDyn = false;
      if (hasDyn_ && store_->has(p)) {
        const uint8_t* sd = store_->dynRow(p);
        for (int k = 0; k < B; ++k)
          if (sd[k]) {
            if (!rowHasDyn) {
              std::fill(dynWords.begin(), dynWords.end(), 0);
              rowHasDyn = true;
            }
            const int cLo = k == 0 ? 0 : bandLo_[size_t(k)];
            const int cHi = k == B - 1 ? C : bandLo_[size_t(k) + 1];
            for (int c = cLo; c < cHi; ++c) dynWords[size_t(c >> 6)] |= 1ull << (c & 63);
          }
      }
      const uint16_t* a = cur.cellRow(y);
      const uint16_t* b = ref->cellRow(y + d);
      const uint16_t* there = ref->cellRow(y);
      const uint16_t* ta = cur.cellTexRow(y);
      const uint16_t* tb = ref->cellTexRow(y + d);
      // A cell that looks the same both ways moved with the page only when
      // the rows right above and below it did: its texture is its difference
      // from those rows, and the first row of a plain bar under the page has
      // texture wherever the page's row above it is not the bar's colour, is
      // where it was, and looks like the bar's own rows the step below it. On
      // steps smaller than the bar is tall it was proved at every frame, and
      // written into the page row that was passing under the bar's edge: one
      // row of the bar's colour through every picture and line of text, every
      // few rows of a slow scroll.
      const int yLo = std::max(0, -d), yHi = std::min(H, H - d);
      const uint16_t* aUp = y > yLo ? cur.cellRow(y - 1) : nullptr;
      const uint16_t* bUp = aUp ? ref->cellRow(y - 1 + d) : nullptr;
      const uint16_t* aDn = y + 1 < yHi ? cur.cellRow(y + 1) : nullptr;
      const uint16_t* bDn = aDn ? ref->cellRow(y + 1 + d) : nullptr;
      const auto withItsRows = [&](int c) {
        if (!aUp && !aDn) return false;
        return (!aUp || absDiff(aUp[c], bUp[c]) <= tol) && (!aDn || absDiff(aDn[c], bDn[c]) <= tol);
      };
      bool any = false;
      for (int w = 0; w < words; ++w) {
        // Never from a spot this pair or the last found pinned or standing
        // still, here or where the page moved it: what stays on the screen
        // moves with the page only with the whole view (Firefox's DRM bar
        // pushing the header down) or as a column that lets go. Also leave
        // dynamic page bands (#1537) to snapshotDynamic so video frames are
        // never mixed cell by cell.
        const uint64_t blockedMask = vc[w] | vr[w] | blk[w] | blkRef[w] | lone[size_t(brow) * words + size_t(w)] |
                                     (rowHasDyn ? dynWords[size_t(w)] : 0ull);
        const uint64_t alreadyVer = store_->ver[at + size_t(w)] & ~store_->again[at + size_t(w)];
        uint64_t need = ~(alreadyVer | blockedMask) & full[size_t(w)];
        uint64_t take = 0, moved = 0;
        while (need) {
          const int bit = std::countr_zero(need);
          need &= need - 1;
          const int c = w * 64 + bit;
          if (absDiff(a[c], b[c]) > tol) continue;
          if (absDiff(a[c], there[c]) > tol) {
            take |= 1ull << bit;
            moved |= 1ull << bit;
          } else if ((ta[c] || tb[c]) && absDiff(a[c], b[c]) <= tol / 8) {
            // Repeating at the step's distance repeats exactly (a table's
            // equal rows): what stays put a shade off the page there (a
            // toolbar's edge, a banner that has just stopped) is not it.
            // Written only with the rows around it (withItsRows); where the
            // screen shows the page is judged as it was.
            moved |= 1ull << bit;
            if (!youngMask && withItsRows(c)) take |= 1ull << bit;
          }
        }
        // Refresh `proofAt_` on already-verified cells whenever either `brow`
        // or `bref` still lacks motion proof in this frame so revisiting a
        // captured section and pausing over a newly playing video stays
        // Following without scanning every verified row (#1537).
        uint64_t bp =
            (blockProved[size_t(brow) * words + size_t(w)] & blockProved[size_t(bref) * words + size_t(w)]) | moved;
        uint64_t verNeed = alreadyVer & ~bp & ~blockedMask & full[size_t(w)];
        while (verNeed) {
          const int bit = std::countr_zero(verNeed);
          verNeed &= verNeed - 1;
          const int c = w * 64 + bit;
          if (absDiff(a[c], b[c]) > tol) continue;
          if (absDiff(a[c], there[c]) > tol || ((ta[c] || tb[c]) && absDiff(a[c], b[c]) <= tol / 8))
            moved |= 1ull << bit;
        }
        blockProved[size_t(brow) * words + size_t(w)] |= moved;
        blockProved[size_t(bref) * words + size_t(w)] |= moved;
        mask[size_t(w)] = take;
        proved[size_t(w)] = moved;
        any |= take != 0;
      }
      // `proved` from here: the cells that showed the page here (moved with
      // it, or textured and agreeing outside what is learned to stay put).
      if (any) {
        const uint64_t* notClear = blk;
        // Under a see-through bar (watchVeils()) the page is there, but not
        // clear: only as seen, so that a clear look at it replaces it.
        uint64_t* gave = &gave_[size_t(y) * size_t(words)];
        if (veiledCells(y, veiled)) {
          veiledBlk.resize(size_t(words));
          for (int w = 0; w < words; ++w) {
            veiledBlk[size_t(w)] = blk[w] | veiled[size_t(w)];
            veiled[size_t(w)] &= mask[size_t(w)];
            mask[size_t(w)] &= ~veiled[size_t(w)];
            veiled[size_t(w)] &= ~store_->prov[at + size_t(w)];
            gave[w] = veiled[size_t(w)];
          }
          writeCells(p, f.row(y), cur.bandRow(y), cur.bandTexRow(y), veiled.data(), 1, blk);
          notClear = veiledBlk.data();
        }
        writeCells(p, f.row(y), cur.bandRow(y), cur.bandTexRow(y), mask.data(), 2, notClear);
        if (!start_.pixels.empty() && p >= start_.pos && p < start_.pos + H)
          for (int w = 0; w < words; ++w)
            for (uint64_t bits = mask[size_t(w)]; bits; bits &= bits - 1)
              start_.wrote[size_t(p - start_.pos) * size_t(C) + size_t(w * 64 + std::countr_zero(bits))] = uint16_t(y);
        for (int w = 0; w < words; ++w) {
          gave[w] |= mask[size_t(w)];
          store_->again[at + size_t(w)] &= ~mask[size_t(w)];
        }
      }
      for (int w = 0; w < words; ++w)
        for (uint64_t bits = proved[size_t(w)]; bits; bits &= bits - 1) {
          const int c = w * 64 + std::countr_zero(bits);
          proofAt_[size_t(brow) * C + c] = frameSerial_;
          proofAt_[size_t(bref) * C + c] = frameSerial_;
        }
    }
  }
  // 2. The last frame's cells that nothing proved, where this pair did not
  // find them standing still (flushPending): one seen once with texture (a
  // frame's new rows on a fast flick, a video that changes from frame to
  // frame) is written as seen where the screen showed the page there
  // (pageArea); a plain one is a vote for its colour. While the mask is young
  // they wait longer (at most 8 frames), until it can know what is pinned and
  // where the page is.
  // A bound, not a leak: while the mask is young (it stays so through a
  // scroll whose every step is under learnMinStep rows) each waiting frame
  // holds up to a whole frame of pixels, at most 8 of them, and spare_ keeps
  // their buffers: about 9 frames at the peak (at 3840x2160 some 300 MB),
  // whatever the session's length.
  if (!pending_.empty()) narrowPending(pending_.back(), blocked, cur, pos);
  const bool young = youngMask && pending_.size() < 8;
  if (!young) {
    std::vector<uint64_t> area;
    std::vector<uint64_t> near;
    pageArea(area, &near);
    flushPending(blocked, area, near, false);
  }
  // 3. This frame's cells that nothing is written for yet wait for the next:
  //    their pixels (cell spans, not whole rows), the row's bands, which cells
  //    they are and which of them are plain.
  if (spare_.empty()) {
    pending_.emplace_back();
  } else {
    pending_.push_back(std::move(spare_.back()));
    spare_.pop_back();
  }
  Pending& pend = pending_.back();
  pend.pos = pos;
  pend.rows.clear();
  pend.edges.clear();
  std::vector<const PaneEdge*> sharedEdges;
  if (!staticOff_ && !viewMoved_) {
    for (const PaneEdge& e : paneEdges_) {
      if (e.sharedCell < 0 || e.xFrom >= e.xTo) continue;
      sharedEdges.push_back(&e);
      pend.edges.push_back({});
      pend.edges.back().cell = e.sharedCell;
    }
  }
  std::vector<uint8_t> strictRow;
  int pageRow0 = 0, pageRow1 = blockRowCount_ - 1;
  strictRows(strictRow, &pageRow0, &pageRow1);
  const int B = cur.bands, P = opts_.cellPx;
  for (int y = 0; y < H; ++y) {
    const long long p = pos + y;
    if (p < allowLo_ || p >= allowHi_ || (viewMoved_ && !(d > 0 && p >= bot0))) continue;
    const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
    const bool inPageRows = brow >= pageRow0 && brow <= pageRow1;
    const size_t at = size_t(p - store_->origin) * words;
    // Page cells the excluded rectangle covered in a placed frame, and those
    // a placed frame showed outside it (pinned or not): finish() counts the
    // first that are not the second and that nothing was written for.
    for (int w = 0; w < words; ++w) {
      const uint64_t e = exclWords_[size_t(brow) * words + size_t(w)];
      store_->hid[at + size_t(w)] |= e;
      store_->vis[at + size_t(w)] |= ~e & full[size_t(w)];
    }
    // Capture live pixels of cells shared with confirmed static side panes
    // directly from this frame while capture-time exclusion, loose-part, and
    // neighbouring page-block guards are known (shared cells are blocked in
    // `mask`, so `pend.pixels` never holds them).
    for (size_t ei = 0; ei < sharedEdges.size(); ++ei) {
      const PaneEdge& e = *sharedEdges[ei];
      const int c = e.sharedCell, cp = e.pageCell;
      const size_t bi = size_t(brow) * size_t(C) + size_t(c);
      const size_t bp = size_t(brow) * size_t(C) + size_t(cp);
      if (excl_[bi] || (e.dynamic ? ghost_[bp] : ghost_[bi])) continue;
      if ((blocked[size_t(brow) * words + size_t(cp >> 6)] >> (cp & 63)) & 1ull) continue;
      if (const EdgeStrip* strip = edgeStripFor(c, false);
          strip && strip->count > 0 && p >= strip->origin && p < strip->origin + strip->count &&
          strip->lvl[size_t(p - strip->origin)] >= 2)
        continue;
      PendingEdge& pe = pend.edges[ei];
      const size_t eSlot = pe.rows.size();
      pe.rows.push_back(y);
      pe.px.resize((eSlot + 1) * size_t(P) * 4, 0);
      const int x0 = c * P, nPx = std::min(width_ - x0, P);
      std::memcpy(&pe.px[eSlot * size_t(P) * 4], f.row(y) + size_t(x0) * 4, size_t(nPx) * 4);
    }
    bool open = false;
    const bool underBar = veiledCells(y, veiled);
    const uint16_t* tRow = cur.cellTexRow(y);
    for (int w = 0; w < words; ++w) {
      const uint64_t blkW = brow < retBr ? full[size_t(w)] : blocked[size_t(brow) * words + size_t(w)];
      uint64_t m = ~(store_->prov[at + size_t(w)] | blkW) & full[size_t(w)];
      // Plain cells on an unverified provisional cell (e.g. a 1-frame transient
      // overlay edge flushed before a second plain frame arrived) still flow to
      // flushPending so 2+ plain votes can overrule it (#1537), but never from
      // non-page header/footer rows outside [pageRow0, pageRow1] (#2510).
      uint64_t provUnver = inPageRows ? (store_->prov[at + size_t(w)] & ~store_->ver[at + size_t(w)] & ~blkW &
                                         ~veto[size_t(brow) * words + size_t(w)] & full[size_t(w)])
                                      : 0ull;
      if (underBar) provUnver &= ~veiled[size_t(w)];
      while (provUnver) {
        const int bit = std::countr_zero(provUnver);
        provUnver &= provUnver - 1;
        if (!tRow[w * 64 + bit]) m |= 1ull << bit;
      }
      mask[size_t(w)] = m;
      open |= m != 0;
    }
    if (!open) continue;
    // A plain cell that shows the colour its page cell already leads with is
    // one vote more, at once; only a new one or another colour waits for the
    // next pair (most of a frame's plain cells, every frame).
    {
      const uint16_t* t = tRow;
      const uint16_t* v = cur.cellRow(y);
      const size_t row = size_t(p - store_->origin) * C;
      uint8_t* val = &store_->plainVal[row];
      uint8_t* votes = &store_->plainVotes[row];
      const uint32_t* lead = &store_->plainRgb[row];
      const uint32_t* shown = cur.sampleRow(y);
      const int same = kPlainSame;
      // Where only the page's own colour counts (strictRows), every vote is
      // left to flushPending, which looks at the cell's pixels.
      const bool strict = strictRow[size_t(brow)] != 0;
      open = false;
      for (int w = 0; w < words; ++w) {
        for (uint64_t bits = mask[size_t(w)]; bits; bits &= bits - 1) {
          const int c = w * 64 + std::countr_zero(bits);
          if (t[c] || ((veto[size_t(brow) * words + size_t(w)] >> (c & 63)) & 1)) continue;
          if ((store_->prov[at + size_t(w)] >> (c & 63)) & 1ull) continue;
          if (strict && c >= cellLo_ && c < cellHi_) continue;
          const int count = votes[c] & 0x7F;
          // The same colour, not only as bright (see flushPending).
          if (count >= 1 && std::abs(int(val[c]) - std::min(255, v[c] / 64)) <= same &&
              (lead[c] == shown[c] || sameColour(lead[c], shown[c]))) {
            votes[c] = uint8_t(std::min(127, count + 1) | (votes[c] & 0x80));
            mask[size_t(w)] &= ~(1ull << (c & 63));
          }
        }
        open |= mask[size_t(w)] != 0;
      }
      if (!open) continue;
    }
    const size_t slot = pend.rows.size();
    pend.rows.push_back(y);
    pend.pixels.resize((slot + 1) * size_t(width_) * 4);
    pend.bands.resize((slot + 1) * size_t(B) * 2);
    pend.open.resize((slot + 1) * size_t(words));
    std::memcpy(&pend.open[slot * size_t(words)], mask.data(), size_t(words) * 8);
    pend.plain.resize((slot + 1) * size_t(words));
    pend.cells.resize((slot + 1) * size_t(C));
    std::memcpy(&pend.cells[slot * size_t(C)], cur.cellRow(y), size_t(C) * 2);
    pend.passed.resize((slot + 1) * size_t(words));
    std::fill_n(&pend.passed[slot * size_t(words)], words, 0);
    {
      uint64_t* pl = &pend.plain[slot * size_t(words)];
      std::fill(pl, pl + words, 0);
      const uint16_t* t = cur.cellTexRow(y);
      for (int c = 0; c < C; ++c)
        if (!t[c] && !((veto[size_t(brow) * words + size_t(c >> 6)] >> (c & 63)) & 1)) pl[c >> 6] |= 1ull << (c & 63);
    }
    const uint8_t* row = f.row(y);
    uint8_t* to = &pend.pixels[slot * size_t(width_) * 4];
    for (int w = 0; w < words; ++w) {
      uint64_t bits = mask[size_t(w)];
      while (bits) {
        const int c = w * 64 + std::countr_zero(bits);
        int e = c + 1;
        bits &= bits - 1;
        while (bits && w * 64 + std::countr_zero(bits) == e) {
          ++e;
          bits &= bits - 1;
        }
        const int x0 = c * P, x1 = std::min(width_, e * P);
        std::memcpy(to + size_t(x0) * 4, row + size_t(x0) * 4, size_t(x1 - x0) * 4);
      }
    }
    std::memcpy(&pend.bands[slot * size_t(B) * 2], cur.bandRow(y), size_t(B) * 2);
    std::memcpy(&pend.bands[slot * size_t(B) * 2 + size_t(B)], cur.bandTexRow(y), size_t(B) * 2);
  }
  std::erase_if(pend.edges, [](const PendingEdge& pe) { return pe.rows.empty(); });
  if (pend.rows.empty() && pend.edges.empty()) {
    spare_.push_back(std::move(pend));
    pending_.pop_back();
  }
  // The extent follows the frame even where a row has nothing written yet.
  top_ = hasFrame_ ? std::max(allowLo_, std::min(top_, fTop)) : std::max(allowLo_, fTop);
  bottom_ = hasFrame_ ? std::min(allowHi_, std::max(bottom_, fBottom)) : std::min(allowHi_, fBottom);
  r.addedTop = int(std::max<long long>(0, top0 - top_));
  r.addedBottom = int(std::max<long long>(0, bottom_ - bot0));
  if (!hasFrame_) {
    r.addedTop = 0;
    r.addedBottom = int(bottom_ - top_);
  }
}

// The waiting cells of placed frames, where they are not blocked now and
// nothing is written for them yet, the oldest frame first: one with texture
// is written as seen where the screen shows the page there (`area`, per block
// row as words); a plain one is a vote for its colour (#1538). No pair tells
// whether a cell of one even colour moved with the page or stayed on the
// screen (white space, a banner's flat inside, a stripe down a banner's
// border), so none is written as the page; the colour most frames showed at
// that spot of the page leads (a page row passes under a bottom banner in a
// few frames and shows the page in the many others), its pixels are in the
// image (not for placing frames: the store does not count them as written),
// and finish() takes it where nothing was proved or seen.
// Whether a plain cell's colour (its value / 64) is the page's own background
// so far: the first screen's most common colour, or the one most often behind
// the text that moved with the page (learn).
bool ScrollTracker::pageBackgroundBin(int bin) const {
  const unsigned tol = unsigned(opts_.cellTolerance);
  const int reach = int(tol / 64);
  if (pageSwitched_) return absDiff(uint16_t(std::min(255, bin) * 64 + 32), uint16_t(activeBgCell_)) <= tol;
  return absDiff(uint16_t(std::min(255, bin) * 64 + 32), uint16_t(pageCell_)) <= tol ||
         (pageBgBin_ >= 0 && std::abs(bin - pageBgBin_) <= reach);
}

void ScrollTracker::noteBehindColour(uint32_t colour) {
  ++behindColourAll_;
  if (behindColours_[behindColourLast_].count && behindColours_[behindColourLast_].colour == colour) {
    ++behindColours_[behindColourLast_].count;
    return;
  }
  size_t rarest = 0;
  for (size_t i = 0; i < behindColours_.size(); ++i) {
    SeenColour& seen = behindColours_[i];
    if (seen.count && seen.colour == colour) {
      ++seen.count;
      behindColourLast_ = i;
      return;
    }
    if (seen.count < behindColours_[rarest].count) rarest = i;
  }
  // A new colour takes the rarest one's place and its count (so a colour that
  // comes late is not thrown out again by the next new one).
  behindColours_[rarest].colour = colour;
  ++behindColours_[rarest].count;
  behindColourLast_ = rarest;
}

bool ScrollTracker::pageBackgroundColour(uint32_t colour) const {
  if (pageSwitched_) return nearRgb(colour, activeBgColour_, 12);
  if (sameColour(colour, pageColour_)) return true;
  // The kept colours that are this one (a shade apart in a dithered or
  // slowly shaded background count together), once enough were counted for
  // a share to mean something.
  if (behindColourAll_ < 256) return false;
  uint64_t count = 0;
  for (const SeenColour& seen : behindColours_)
    if (seen.count && sameColour(colour, seen.colour)) count += seen.count;
  return 8 * count >= behindColourAll_;
}

// Per block row of the screen: a plain cell's vote counts there only in the
// page's own background colour. The rows above the first and under the last
// row that changes (pageRows_), and that first and last row themselves where
// rows that never change lie beyond them: a bar's first or last rows may
// share the 8-row block with the page's, and were voted into the page rows
// passing them, on a crawl more often than the page itself in the frames
// left. None while no row is known to change.
void ScrollTracker::strictRows(std::vector<uint8_t>& out, int* first, int* last) const {
  const int R = blockRowCount_;
  int r0 = 0, r1 = R - 1;
  while (r0 < R && !pageRows_[size_t(r0)]) ++r0;
  while (r1 >= 0 && !pageRows_[size_t(r1)]) --r1;
  out.assign(size_t(R), 0);
  if (r0 > r1) {
    r0 = 0;
    r1 = R - 1;
  } else {
    for (int r = 0; r < R; ++r) out[size_t(r)] = r < r0 || r > r1 || (r == r0 && r0 > 0) || (r == r1 && r1 < R - 1);
  }
  if (first) *first = r0;
  if (last) *last = r1;
}

void ScrollTracker::flushPending(const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area,
                                const std::vector<uint64_t>& near, bool finishing) {
  const int words = store_->words, C = cells_, B = int(bandLo_.size()) - 1, P = opts_.cellPx;
  const int same = kPlainSame;
  std::vector<uint64_t> full(static_cast<size_t>(words), ~0ull), mask(static_cast<size_t>(words));
  if (C % 64) full[size_t(words - 1)] = (1ull << (C % 64)) - 1;
  std::vector<uint8_t> flatCell(size_t(P) * 4);
  // Screen columns with nothing held back in them anywhere: what a frame
  // shows plain there can only be the page (a rule down the page, the page's
  // own margin), so its votes count as in the page's area.
  std::vector<uint64_t> clearCols(full);
  for (size_t k = 0; k < blocked.size(); ++k) clearCols[k % size_t(words)] &= ~blocked[k];
  // A cell in the page's own background colour: most of its pixels are (a
  // rule down the page through the cell's middle leaves it the page's).
  const auto pageColouredCell = [&](const uint8_t* row, int c) {
    const int x0 = c * P, x1 = std::min(width_, x0 + P);
    int n = 0;
    uint32_t last = 0;
    bool lastIs = false;
    for (int x = x0; x < x1; ++x) {
      const uint32_t v = px(row + size_t(x) * 4);
      if (x == x0 || v != last) {
        last = v;
        lastIs = pageBackgroundColour(v);
      }
      n += lastIs;
    }
    return 2 * n > x1 - x0;
  };
  // The rows of the screen the page moves through, first to last (pageRows_).
  // A plain cell above or under them is not in the page's area, whatever its
  // column shows further down: a title bar over the page before anything
  // learned it stays there, the desktop along the region's edge. Its colour
  // counts only where it is the page's own background, as anywhere the screen
  // does not show the page (strictRows).
  int pageRow0 = 0, pageRow1 = blockRowCount_ - 1;
  std::vector<uint8_t> strictRow;
  strictRows(strictRow, &pageRow0, &pageRow1);
  for (const Pending& pend : pending_) {
    for (size_t slot = 0; slot < pend.rows.size(); ++slot) {
      const int y = pend.rows[slot];
      const long long p = pend.pos + y;
      if (!store_->has(p) || p < allowLo_ || p >= allowHi_) continue;
      const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
      const size_t at = size_t(p - store_->origin) * words;
      const uint64_t* blk = &blocked[size_t(brow) * words];
      // The page's last rows, that only the last frame showed beyond what
      // the frames before it did (the frame Done takes, past a stream that
      // went stale): the page's wherever nothing stays, when the capture ends.
      const bool fresh = finishing && &pend == &pending_.back() && pend.pos == lastPos_ && (p < extentLo0_ || p >= extentHi0_);
      const uint64_t* page = fresh ? full.data() : &area[size_t(brow) * words];
      const uint64_t* beside = fresh ? full.data() : &near[size_t(brow) * words];
      const uint64_t* open = &pend.open[slot * size_t(words)];
      const uint64_t* plain = &pend.plain[slot * size_t(words)];
      const uint8_t* px = &pend.pixels[slot * size_t(width_) * 4];
      const uint8_t* counted = &store_->plainVotes[size_t(p - store_->origin) * C];
      std::vector<uint64_t> dynWords;
      bool rowHasDyn = false;
      if (hasDyn_) {
        const uint8_t* sd = store_->dynRow(p);
        for (int k = 0; k < B; ++k)
          if (sd[k]) {
            if (!rowHasDyn) {
              dynWords.assign(static_cast<size_t>(words), 0);
              rowHasDyn = true;
            }
            const int cLo = k == 0 ? 0 : bandLo_[size_t(k)];
            const int cHi = k == B - 1 ? C : bandLo_[size_t(k) + 1];
            for (int c = cLo; c < cHi; ++c) dynWords[size_t(c >> 6)] |= 1ull << (c & 63);
          }
      }
      bool any = false;
      for (int w = 0; w < words; ++w) {
        const uint64_t dw = rowHasDyn ? dynWords[size_t(w)] : 0ull;
        mask[size_t(w)] = ~(store_->prov[at + size_t(w)] | blk[w] | plain[w] | dw) & full[size_t(w)] & open[w] & page[w];
        // Not where two frames already showed the page plain (a side bar's
        // line caught once as it settled into place): two against one.
        for (uint64_t bits = mask[size_t(w)]; bits; bits &= bits - 1) {
          const int c = w * 64 + std::countr_zero(bits);
          if ((counted[c] & 0x7F) >= 2) mask[size_t(w)] &= ~(1ull << (c & 63));
        }
        any |= mask[size_t(w)] != 0;
      }
      if (any) {
        const uint16_t* bands = &pend.bands[slot * size_t(B) * 2];
        writeCells(p, px, bands, bands + B, mask.data(), 1, blk);
      }
      // The plain ones' votes: a count (up to 127) and whether the leading
      // colour was seen where the screen showed the page (the top bit), which
      // takes over from one seen elsewhere that it agrees with (a header's
      // background a shade off the page's). Plain votes also overrule a cell
      // seen once (a side bar's line caught as it moved into
      // place, a box a frame showed once): two that agree overrule it.
      uint8_t* val = &store_->plainVal[size_t(p - store_->origin) * C];
      uint8_t* votes = &store_->plainVotes[size_t(p - store_->origin) * C];
      uint32_t* lead = &store_->plainRgb[size_t(p - store_->origin) * C];
      int start = -1;
      const auto put = [&](int e) {
        if (start < 0) return;
        const int x0 = start * P, x1 = std::min(width_, e * P);
        canvas_.writeSpan(p, x0, x1, px + size_t(x0) * 4);
        start = -1;
      };
      for (int c = 0; c < C; ++c) {
        const int w = c >> 6;
        const uint64_t bit = 1ull << (c & 63);
        const bool inDyn = rowHasDyn && ((dynWords[size_t(w)] & bit) != 0);
        bool take = false;
        const uint8_t v = uint8_t(std::min(255, pend.cells[slot * size_t(C) + size_t(c)] / 64));
        // Not in the side margins (the columns left out of the frames' vote:
        // a scroll bar, a shadow). A scroll bar's track is not the page's
        // colour, and its votes from the rows under a header that stays are
        // what outweighs the thumb passing every row of the page once: without
        // them the thumb was drawn down the image in long pieces.
        const bool margin = c < cellLo_ || c >= cellHi_;
        const bool pageRow = fresh || margin || (brow >= pageRow0 && brow <= pageRow1);
        const bool strict = !fresh && !margin && strictRow[size_t(brow)];
        const bool inArea = ((page[w] | clearCols[size_t(w)]) & bit) != 0 && pageRow;
        // Where the screen does not show the page, only the page's own
        // background counts: another colour there is the flat inside of what
        // stays on the screen (an advertisement's red beside its artwork,
        // seen once at each page row on a fast flick), never the page's.
        // The page's own background by colour, and two votes agree by colour:
        // as bright as the page says little in a dark window, where a title
        // bar, a pane and the desktop beside the window all are, and each was
        // voted into the page's rows that passed under it.
        const bool hasProv = (store_->prov[at + size_t(w)] & bit) != 0;
        // Only plain cells inside the screen's confirmed page area may vote
        // onto or overrule an existing provisional cell; flat header/footer
        // chrome matching pageColour_ outside pageRow/inArea must never punch
        // holes into provisional video pixels (#2510).
        if (!inDyn && (open[w] & plain[w] & bit) && !((store_->ver[at + size_t(w)] | blk[w]) & bit)) {
          const uint32_t now = cellSample(px, c, P, width_);
          if (inArea || (!hasProv && (pageSwitched_ ? pageBackgroundColour(now) : pageBackgroundBin(v)))) {
            // Above and under the page's rows, and in their first and last
            // block row where a bar may lie in it, the page's own background is
            // a colour; in the rows between, as bright as the page counts as it
            // did (a pale box of the page in a column that showed no text
            // lately).
            if (strict && !pageColouredCell(px, c)) {
              put(c);
              continue;
            }
            int count = votes[c] & 0x7F;
            bool fromArea = (votes[c] & 0x80) != 0;
            const bool agrees = count > 0 && std::abs(int(val[c]) - int(v)) <= same &&
                                sameColour(lead[c], now);
            if (count == 0) {
              take = true;
              count = 1;
              fromArea = inArea;
            } else if (agrees) {
              count = std::min(127, count + 1);
              if (inArea && !fromArea) {
                take = true;
                fromArea = true;
              }
            } else if (--count == 0) {
              take = true;
              count = 1;
              fromArea = inArea;
            }
            if (take) {
              val[c] = v;
              lead[c] = now;
            }
            votes[c] = uint8_t(count | (fromArea ? 0x80 : 0));
            // A cell seen once, overruled only by plain votes from the page's area.
            if (hasProv && inArea && fromArea && count >= 2 && agrees) {
              store_->prov[at + size_t(w)] &= ~bit;
              take = true;
            }
            if ((store_->prov[at + size_t(w)] & bit)) take = false;
          }
        }
        if (take && !(votes[c] & 0x80) && !(beside[w] & bit)) {
          // Seen only where the screen does not show the page: the page's
          // background, flat (the cell's most common pixel), never a detail
          // of what stays on the screen there (a banner's border down its
          // side, one pixel of a margin's cell). One cell beside the page's
          // area it keeps its pixels: the page's own edge lies there (an
          // image's last column of pixels, a box's border).
          put(c);
          const int x0 = c * P, x1 = std::min(width_, x0 + P);
          uint32_t pick = 0;
          int most = 0;
          for (int x = x0; x < x1; ++x) {
            uint32_t a, b;
            std::memcpy(&a, px + size_t(x) * 4, 4);
            int n = 0;
            for (int k = x0; k < x1; ++k) {
              std::memcpy(&b, px + size_t(k) * 4, 4);
              n += a == b;
            }
            if (n > most) {
              most = n;
              pick = a;
            }
          }
          for (int x = x0; x < x1; ++x) std::memcpy(&flatCell[size_t(x - x0) * 4], &pick, 4);
          canvas_.writeSpan(p, x0, x1, flatCell.data());
          continue;
        }
        if (take) {
          if (start < 0) start = c;
        } else {
          put(c);
        }
      }
      put(C);
      // What is left was seen outside the page's area. In a column that is
      // blank most of the way (the avatars beside a page's comments) nothing
      // proves the page. Where the next frame showed something else at that
      // place of the screen, it did not stay there (as the plain strip beside
      // a side bar does): its pixels wait in the image for finish() (#3177).
      // Never along the right edge, where a browser's scroll bar handle moves.
      const uint64_t* passed = &pend.passed[slot * size_t(words)];
      const auto left = [&](int c) {
        if ((c + 3) * P >= width_) return false;
        const size_t w = size_t(c >> 6);
        const uint64_t known = blk[w] | store_->prov[at + w] | store_->ver[at + w] | store_->once[at + w] | (rowHasDyn ? dynWords[w] : 0ull);
        return ((open[w] & passed[w] & ~known) >> (c & 63) & 1) && !votes[c];
      };
      for (int c = 0; c < C;) {
        if (!left(c)) {
          ++c;
          continue;
        }
        int e = c + 1;
        while (e < C && left(e)) ++e;
        canvas_.writeSpan(p, c * P, std::min(width_, e * P), px + size_t(c * P) * 4);
        seenOnce_.push_back({p, y, c, e});
        for (int k = c; k < e; ++k) store_->once[at + size_t(k >> 6)] |= 1ull << (k & 63);
        c = e;
      }
    }
    // Provisional capture of scrolling sub-pixels in a cell shared with a
    // static side pane from capture-time `pend.edges` (covers single-frame
    // rows on consecutive fast flicks; verified pairs in noteStatic take
    // precedence).
    if (!staticOff_) {
      for (const PendingEdge& pe : pend.edges) {
        const auto it = std::find_if(paneEdges_.begin(), paneEdges_.end(),
                                     [&](const PaneEdge& e) { return e.sharedCell == pe.cell; });
        if (it == paneEdges_.end()) continue;
        const int c = pe.cell, cp = it->pageCell;
        int band = 0;
        if (hasDyn_)
          for (int k = 0; k < B; ++k)
            if (c >= (k == 0 ? 0 : bandLo_[size_t(k)]) && c < (k == B - 1 ? C : bandLo_[size_t(k) + 1])) {
              band = k;
              break;
            }
        const int x0 = c * P, nPx = std::min(width_ - x0, P);
        std::vector<std::pair<size_t, long long>> eligible;
        eligible.reserve(pe.rows.size());
        long long pLo = 0, pHi = 0;
        for (size_t slot = 0; slot < pe.rows.size(); ++slot) {
          const int y = pe.rows[slot];
          const long long p = pend.pos + y;
          if (!store_->has(p) || p < allowLo_ || p >= allowHi_) continue;
          const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
          const uint64_t* blk = &blocked[size_t(brow) * words];
          const bool fresh =
              finishing && &pend == &pending_.back() && pend.pos == lastPos_ && (p < extentLo0_ || p >= extentHi0_);
          const uint64_t* page = fresh ? full.data() : &area[size_t(brow) * words];
          if (!(((page[cp >> 6] & ~blk[cp >> 6]) >> (cp & 63)) & 1ull)) continue;
          if (hasDyn_ && store_->isDyn(p, band)) continue;
          if (eligible.empty()) {
            pLo = p;
            pHi = p + 1;
          } else {
            pLo = std::min(pLo, p);
            pHi = std::max(pHi, p + 1);
          }
          eligible.emplace_back(slot, p);
        }
        if (eligible.empty()) continue;
        EdgeStrip* strip = edgeStripFor(c, true);
        const long long nlo = strip->count ? std::min(strip->origin, pLo) : pLo;
        const long long nhi = strip->count ? std::max(strip->origin + strip->count, pHi) : pHi;
        if (nhi - nlo > opts_.maxOutputRows + 2LL * height_) continue;
        strip->ensure(pLo, pHi, P);
        for (const auto& [slot, p] : eligible) {
          const size_t atRow = size_t(p - strip->origin);
          if (strip->lvl[atRow] >= 1) continue;
          std::memcpy(&strip->px[atRow * size_t(P) * 4], &pe.px[slot * size_t(P) * 4], size_t(nPx) * 4);
          strip->lvl[atRow] = 1;
        }
      }
    }
  }
  for (Pending& pend : pending_) {
    pend.edges.clear();
    spare_.push_back(std::move(pend));
  }
  pending_.clear();
}

// What changes in place (a video) is left to snapshotDynamic, which takes it
// from a placed frame. None comes any more once the capture ends (#3068): where
// the image has nothing of it yet, `last` fills it, the cells of the last placed
// frame that flushPending left waiting. Not the screen at the end: a tooltip or
// a link's address that came up at rest changes in place too.
void ScrollTracker::fillDynamic(const Pending& last, const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area) {
  const int B = int(bandLo_.size()) - 1;
  const size_t W = size_t(store_->words);
  std::vector<uint64_t> mask(W);
  for (size_t slot = 0; slot < last.rows.size(); ++slot) {
    const int y = last.rows[slot];
    const long long p = last.pos + y;
    if (!store_->has(p) || p < allowLo_ || p >= allowHi_) continue;
    const size_t row = size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * W;
    const bool fresh = p < extentLo0_ || p >= extentHi0_;
    std::fill(mask.begin(), mask.end(), 0);
    for (int k = 0; k < B; ++k) {
      if (!store_->isDyn(p, k)) continue;
      for (int c = k == 0 ? 0 : bandLo_[size_t(k)]; c < (k == B - 1 ? cells_ : bandLo_[size_t(k) + 1]); ++c)
        if (store_->level(p, c) == 0 && !store_->plain(p, c)) mask[size_t(c >> 6)] |= 1ull << (c & 63);
    }
    for (size_t w = 0; w < W; ++w) mask[w] &= last.open[slot * W + w] & ~blocked[row + w] & (fresh ? ~0ull : area[row + w]);
    const uint16_t* bands = &last.bands[slot * size_t(B) * 2];
    writeCells(p, &last.pixels[slot * size_t(width_) * 4], bands, bands + B, mask.data(), 1, &blocked[row]);
  }
}

// The screen's page area now (#1538), per block row as words. Down each
// column of blocks, what is pinned, stood still, lies under a loose part or
// is excluded splits the column into stretches; a stretch in which a pair
// showed the page within the last kAreaFrames placed frames is the page's,
// all of it, out to the frame's edge (the page's last rows that only the last
// frame showed, below rows the page moved through). A cell seen only once is
// written only there: a flick's new rows beside the page's, never a column's
// or a bar's that no pair could learn (the middle of a contents column a step
// over half the frame jumped past is in a stretch that never showed the page).
// `near`: also one cell beside it, where nothing is known to stay (see
// flushPending).
void ScrollTracker::pageArea(std::vector<uint64_t>& out, std::vector<uint64_t>* near) const {
  const int C = cells_, R = blockRowCount_, words = store_->words;
  out.assign(size_t(R) * words, 0);
  const auto stuck = [&](size_t i) { return blocked_[i] || ghost_[i] || excl_[i]; };
  const auto has = [&](int r, int c) { return ((out[size_t(r) * words + size_t(c >> 6)] >> (c & 63)) & 1) != 0; };
  for (int c = 0; c < C; ++c)
    for (int r = 0; r < R;) {
      if (stuck(size_t(r) * C + c)) {
        ++r;
        continue;
      }
      int e = r;
      bool page = false;
      int movedBlocks = 0;
      for (; e < R && !stuck(size_t(e) * C + c); ++e) {
        const size_t idx = size_t(e) * C + c;
        const uint32_t at = proofAt_[idx];
        page |= at && frameSerial_ - at <= kAreaFrames;
        movedBlocks += pageMoved_[idx] != 0;
      }
      // On captures with playing video, keep unstuck stretches of confirmed
      // scrolling columns in the page's area so smooth non-background video
      // areas are not dropped when proofAt_ ages past kAreaFrames (#2510).
      if (!page && hasDyn_ && movedBlocks >= 2) page = true;
      if (page)
        for (int k = r; k < e; ++k) out[size_t(k) * words + size_t(c >> 6)] |= 1ull << (c & 63);
      r = e;
    }
  if (!near) return;
  *near = out;
  for (int r = 0; r < R; ++r)
    for (int c = 0; c < C; ++c)
      if (!has(r, c) && !stuck(size_t(r) * C + c) && ((c > 0 && has(r, c - 1)) || (c + 1 < C && has(r, c + 1))))
        (*near)[size_t(r) * words + size_t(c >> 6)] |= 1ull << (c & 63);
}

// What a waiting frame's next pair found pinned or standing still is not
// written from it, whenever it is written. Nor, in the frame's first and last
// block rows, a cell with texture that the next frame, the page moved, shows
// the same at the same place of the screen: a line along the region's edge
// (the dark row under Firefox's page on Cinnamon) stays there, one row of a
// block that moves with the page, so the block is never held back, and it
// was written into the page's rows as seen once (#1796). The page's own new
// rows at the edge are where the next frame shows other rows, and that pair
// proves them where they moved to.
void ScrollTracker::narrowPending(Pending& pend, const std::vector<uint64_t>& blocked, const Signature& cur,
                                  long long pos) const {
  const int words = store_->words, C = cells_, R = opts_.blockRows;
  const unsigned tol = unsigned(opts_.cellTolerance);
  const bool moved = pend.pos != pos && !viewMoved_;
  for (size_t slot = 0; slot < pend.rows.size(); ++slot) {
    const int y = pend.rows[slot];
    const int brow = std::min(y / R, blockRowCount_ - 1);
    uint64_t* open = &pend.open[slot * size_t(words)];
    for (int w = 0; w < words; ++w) open[w] &= ~blocked[size_t(brow) * words + size_t(w)];
    if (!moved) continue;
    const uint16_t* was = &pend.cells[slot * size_t(C)];
    const uint16_t* now = cur.cellRow(y);
    // What stays on the screen looks the same there, all but exactly: the faint
    // edge of a round picture on a blank page is close to blank, but has texture.
    const uint16_t* nowTex = cur.cellTexRow(y);
    for (int w = 0; w < words; ++w) {
      const uint64_t plain = pend.plain[slot * size_t(words) + size_t(w)];
      uint64_t passed = 0;
      for (uint64_t bits = open[w]; bits; bits &= bits - 1) {
        const int k = std::countr_zero(bits), c = w * 64 + k;
        passed |= uint64_t(absDiff(was[c], now[c]) > tol / 4 || (plain >> k & 1) != uint64_t(!nowTex[c])) << k;
      }
      pend.passed[slot * size_t(words) + size_t(w)] |= passed;
    }
    if (y >= R && y < (blockRowCount_ - 1) * R) continue;
    // And the next frame must show something else where the page row moved
    // to: page content that repeats at the step (a rule every step rows)
    // agrees there too. Only cells in sight and not held back there are
    // judged, and a row the next frame cannot show is not judged at all: what
    // the next frame hides there may be the page's (a scroll bar's column
    // keeps its piece of the line).
    const long long ya = y - (pos - pend.pos);
    // A row the next frame cannot show (the page moved it out of the frame)
    // has nothing there to be judged by. A line all along the edge that looks
    // the same in the next frame, the page moved, stays there all the same,
    // and is given up cell by cell where another frame showed the page's cell
    // plain: its vote stands, or it waits with a frame before this one (while
    // the mask is young no frame's votes are cast yet). What no other frame
    // showed clear (a row only this frame held, a cell the excluded rectangle
    // covered in the others) is not given up on a likeness.
    const bool gone = ya < 0 || ya >= height_;
    const long long p = pend.pos + y;
    std::vector<uint64_t> waitsPlain;
    if (gone) {
      waitsPlain.assign(static_cast<size_t>(words), 0);
      for (const Pending& other : pending_) {
        const long long yo = p - other.pos;
        if (&other == &pend || yo < 0 || yo >= height_) continue;
        const auto it = std::lower_bound(other.rows.begin(), other.rows.end(), int(yo));
        if (it == other.rows.end() || *it != int(yo)) continue;
        const size_t at = size_t(it - other.rows.begin()) * size_t(words);
        for (int w = 0; w < words; ++w) waitsPlain[size_t(w)] |= other.open[at + size_t(w)] & other.plain[at + size_t(w)];
      }
    }
    const int browA = gone ? 0 : std::min(int(ya) / R, blockRowCount_ - 1);
    const uint64_t* blkA = &blocked[size_t(browA) * words];
    // A line along the edge: most of the row's cells with texture stay, not
    // a few cells of text that happen to look alike.
    const uint64_t* plain = &pend.plain[slot * size_t(words)];
    const uint16_t* there = gone ? nullptr : cur.cellRow(int(ya));
    std::vector<uint64_t> same(static_cast<size_t>(words), 0);
    int judged = 0, kept = 0;
    for (int w = 0; w < words; ++w)
      for (uint64_t bits = open[w] & ~plain[w]; bits; bits &= bits - 1) {
        const int c = w * 64 + std::countr_zero(bits);
        if (!gone && ((blkA[w] >> (c & 63)) & 1)) continue;
        ++judged;
        if (absDiff(was[c], now[c]) <= tol && (gone || absDiff(was[c], there[c]) > tol)) {
          ++kept;
          const uint64_t bit = 1ull << (c & 63);
          if (!gone || store_->lead(p, c) >= 1 || (waitsPlain[size_t(w)] & bit)) same[size_t(w)] |= bit;
        }
      }
    if (kept >= kEdgeLineCells && 10 * kept >= 9 * judged)
      for (int w = 0; w < words; ++w) open[w] &= ~same[size_t(w)];
  }
}

// Keeps the frame the capture started with, for restoreStart(), while the
// capture is within a quarter of the screen of it.
void ScrollTracker::keepStart(const FrameView& f, const Signature& cur, bool first, long long pos) {
  if (first) {
    start_.pos = start_.low = start_.high = pos;
  } else {
    if (start_.pixels.empty()) return;
    start_.low = std::min(start_.low, pos);
    start_.high = std::max(start_.high, pos);
    if (start_.high - start_.low > height_ / 4) start_ = Start{};
    return;
  }
  const size_t B = bandLo_.size() - 1;
  start_.pixels.resize(size_t(height_) * size_t(width_) * 4);
  start_.bands.resize(size_t(height_) * B * 2);
  start_.excluded = exclWords_;
  start_.wrote.assign(size_t(height_) * size_t(cells_), Start::kNever);
  for (int y = 0; y < height_; ++y) {
    std::memcpy(&start_.pixels[size_t(y) * size_t(width_) * 4], f.row(y), size_t(width_) * 4);
    std::memcpy(&start_.bands[size_t(y) * B * 2], cur.bandRow(y), B * 2);
    std::memcpy(&start_.bands[size_t(y) * B * 2 + B], cur.bandTexRow(y), B * 2);
  }
}

void ScrollTracker::placeFrame(const FrameView& f, Signature& cur, const Signature* ref, int d, long long pos,
                               TrackResult& r) {
  ++frameSerial_;
  compose(f, cur, ref, d, pos, r);
  lastGiven_ = given_;
  if (!taken_.empty()) {
    for (int y = 0; y < height_; ++y) std::memcpy(&taken_[size_t(y) * width_ * 4], f.row(y), size_t(width_) * 4);
    takenPos_ = pos;
  }
  const bool first = !hasFrame_;
  hasFrame_ = true;
  keepStart(f, cur, first, pos);
  if (first) {
    // The most common colour of the first screen: the plain colour of what
    // no frame showed clear, where no pinned part says otherwise.
    std::unordered_map<uint32_t, int> count;
    for (int y = 0; y < height_; y += 4)
      for (int x = 0; x < width_; x += 4) ++count[px(f.row(y) + size_t(x) * 4)];
    int best = -1;
    for (const auto& [k, v] : count)
      if (v > best) {
        best = v;
        pageColour_ = k;
      }
    pageCell_ = ((pageColour_ & 0xFFu) + 2u * ((pageColour_ >> 8) & 0xFFu) + ((pageColour_ >> 16) & 0xFFu)) * 16u;
    activeBgColour_ = pageColour_;
    activeBgCell_ = pageCell_;
  }
  const bool young = learnedSteps_ < opts_.pinAfterSteps + 1;
  // Nor the first or the last screen: a frame of a move of the whole view
  // shows what stays on the screen out of place.
  if (first || (!viewMoved_ && pos <= topCopy_.pos)) keepCopy(f, cur, topCopy_, pos, first || young, 0);
  // Only parts that start in the lower half are drawn from the bottommost
  // frame (see finish).
  if (first || (!viewMoved_ && pos >= bottomCopy_.pos))
    keepCopy(f, cur, bottomCopy_, pos, first || young, height_ / 2 - opts_.blockRows);
  const int frames = std::max(1, framesSincePlaced_);
  if (!first) velocity_ = double(d) / frames;
  if (!first && d != 0) lastMove_ = d;
  lastPos_ = pos;
  std::swap(last_, work_);
  newest_ = &cur;
  if (first || d != 0) movedAt_ = steadyNow_;
  exclRef_ = excl_;
  framesSincePlaced_ = 0;
  skipsSincePlaced_ = 0;
  hintSum_ = 0;
  hintUnc_ = 0;
  hintKnown_ = true;
  r.position = pos;
  r.offset = d;
  r.status = capped_ ? TrackStatus::CapReached : TrackStatus::Placed;
  ++totals_.placed;
  if (capped_) totals_.capReached = true;
}

void ScrollTracker::forgetHints() {
  hintSum_ = 0;
  hintUnc_ = 0;
  hintKnown_ = true;
}

void ScrollTracker::expire(long long nowMs) {
  if (!waiting_.empty() && nowMs - waitingSince_ >= opts_.halfDrawnMs) placeWaiting(waitingSince_ + opts_.halfDrawnMs);
  if (state_ == TrackState::Lost || capped_ || skipRun_ < opts_.lostAfterSkips) return;
  if (settledAt_ < 0 || nowMs - settledAt_ >= opts_.lostAfterMs) state_ = TrackState::Lost;
}

bool ScrollTracker::repeatsAt(int rows) const {
  if (!hasFrame_ || rows <= 0 || rows > height_ / 2) return false;
  // A scrollbar or the capture bar cannot make a step visible to
  // stillFrame. Compare the page only where both rows can vote.
  int compared = 0;
  for (int y = 0; y < height_ - rows; ++y) {
    const int r = y + rows;
    const size_t a = size_t(y / opts_.blockRows) * cells_, b = size_t(r / opts_.blockRows) * cells_;
    bool open = false;
    for (int c = cellLo_; c < cellHi_; ++c) {
      if (closed16_[a + c] || closed16_[b + c] || exclRef_[a + c] || exclRef_[b + c]) continue;
      if (last_->cellRow(y)[c] != last_->cellRow(r)[c] || last_->sampleRow(y)[c] != last_->sampleRow(r)[c])
        return false;
      open = true;
    }
    compared += open;
  }
  return compared >= opts_.minEvidenceRows;
}

// A small mark moving by exactly one period leaves two sets of changed
// rows: where it was and where it arrived. They must be translations of
// each other, and only one direction may explain the entire overlap.
int ScrollTracker::markShift(const Signature& cur, const Signature& ref) const {
  if (texturedRows_.back() < opts_.minEvidenceRows || !excludedRect_.empty()) return 0;
  std::vector<int> changed;
  for (int y = 0; y < height_; ++y)
    if (!cur.sameRow(y, ref, y)) changed.push_back(y);
  const size_t half = changed.size() / 2;
  if (half < 2 || changed.size() % 2) return 0;
  const int distance = changed[half] - changed[0];
  if (distance < opts_.blockRows || distance * 2 > height_) return 0;
  for (size_t i = 0; i < half; ++i)
    if (changed[i + half] - changed[i] != distance ||
        !cur.sameRow(changed[i], ref, changed[i + half]) ||
        !cur.sameRow(changed[i + half], ref, changed[i])) return 0;
  const auto exact = [&](int d) {
    for (int y = std::max(0, -d); y < std::min(height_, height_ - d); ++y)
      if (!cur.sameRow(y, ref, y + d)) return false;
    return true;
  };
  const bool down = exact(distance), up = exact(-distance);
  return down == up ? 0 : down ? distance : -distance;
}

bool ScrollTracker::skipRunLost() const {
  if (skipRun_ < opts_.lostAfterSkips) return false;
  return frameAt_ < 0 || settledAt_ < 0 || frameAt_ - settledAt_ >= opts_.lostAfterMs;
}

namespace {
// Rows next to a blank part by which another view's same part is known.
constexpr int kBlankEdgeRows = 48;
}  // namespace

bool ScrollTracker::blankRow(const Signature& s, int y, const Blank& b) const {
  return std::all_of(s.cellRow(y) + cellLo_, s.cellRow(y) + cellHi_, [&](uint16_t v) { return v == b.cell; }) &&
         std::all_of(s.sampleRow(y) + cellLo_, s.sampleRow(y) + cellHi_, [&](uint32_t v) { return v == b.sample; });
}

bool ScrollTracker::rowStays(const Signature& a, const Signature& b, int y) const {
  return std::equal(a.cellRow(y) + cellLo_, a.cellRow(y) + cellHi_, b.cellRow(y) + cellLo_) &&
         std::equal(a.sampleRow(y) + cellLo_, a.sampleRow(y) + cellHi_, b.sampleRow(y) + cellLo_);
}

ScrollTracker::Blank ScrollTracker::blankAt(const Signature& cur, const Signature& ref, bool bottom) const {
  const auto row = [&](int i) { return bottom ? height_ - 1 - i : i; };
  // What stays may be a header or a footer. Rows of the blank's own colour in it are the blank's.
  int from = 0;
  while (from < height_ && rowStays(cur, ref, row(from))) ++from;
  if (from == height_) return {};
  Blank b;
  b.cell = cur.cellRow(row(from))[cellLo_];
  b.sample = cur.sampleRow(row(from))[cellLo_];
  int end = from;
  while (end < height_ && blankRow(cur, row(end), b)) ++end;
  // Too little is drawn to place the frame by.
  if (end == from || height_ - end < kBlankEdgeRows) return {};
  while (from > 0 && blankRow(cur, row(from - 1), b)) --from;
  b.rows = end - from;
  b.edge = row(end);
  return b;
}

ScrollTracker::BlankSeen ScrollTracker::blankSeen(const Signature& view, const Signature& of, const Blank& b, bool bottom) const {
  const int away = bottom ? -1 : 1;
  // A very light tint is within the tolerance of white, but it isn't blank.
  const auto blank = [&](const Signature& s, int y, int x) { return s.cellRow(y)[x] == b.cell && s.sampleRow(y)[x] == b.sample; };
  int drawn = 0;
  for (int k = 0; k < kBlankEdgeRows; ++k)
    for (int x = cellLo_; x < cellHi_; ++x) drawn += !blank(of, b.edge + away * k, x);
  const int allowed = drawn / 20;
  BlankSeen seen;
  for (int e = bottom ? kBlankEdgeRows - 1 : 0; bottom ? e < height_ : e + kBlankEdgeRows <= height_; ++e) {
    int differ = 0;
    for (int k = 0; k < kBlankEdgeRows && differ <= allowed; ++k) {
      const int y = e + away * k, z = b.edge + away * k;
      const uint16_t *a = view.cellRow(y), *c = of.cellRow(z);
      for (int x = cellLo_; x < cellHi_; ++x)
        differ += absDiff(a[x], c[x]) > unsigned(opts_.cellTolerance) || blank(view, y, x) != blank(of, z, x);
    }
    if (differ > allowed) continue;
    seen.sameRow |= e == b.edge;
    int y = e - away, rows = 0;
    for (; y >= 0 && y < height_ && blankRow(view, y, b); y -= away) ++rows;
    if (rows > seen.rows) {
      seen.rows = rows;
      seen.cut = y < 0 || y >= height_;
    }
  }
  return seen;
}

// After a fast drag of the scrollbar Firefox shows the page with its top or its
// bottom still blank, for 25 to 80 ms (#3037): the rest may match at a wrong
// place, and at the right one the blank would be painted. A page that really is
// blank there looks the same, unless the last placed frame, or one that waited
// long enough, shows that blank beside the same rows.
bool ScrollTracker::looksHalfDrawn(const Signature& cur) {
  bool looks = false;
  for (const bool bottom : {false, true}) {
    Blank& b = waitingBlank_[bottom] = blankAt(cur, *last_, bottom);
    const auto isNew = [&](const Signature& view) {
      const int known = blankSeen(view, cur, b, bottom).rows;
      return known < opts_.halfDrawnRows && b.rows - known >= opts_.halfDrawnRows;
    };
    if (b.rows >= opts_.halfDrawnRows && isNew(*last_) && (!waitingOffered_ || isNew(*waitingSig_)))
      looks = true;
    else
      b.rows = 0;
  }
  return looks;
}

// Whether a frame shows the blank part of the one that waits beside the same
// rows elsewhere: it moves with the page, so it is the page's. Where the view
// ends in it, half as many rows do. The space between two paragraphs is less.
bool ScrollTracker::showsWaitingBlank(const Signature& cur) const {
  bool shows = false;
  for (const bool bottom : {false, true}) {
    if (!waitingBlank_[bottom].rows) continue;
    const BlankSeen seen = blankSeen(cur, *waitingSig_, waitingBlank_[bottom], bottom);
    if (seen.sameRow || seen.rows < opts_.halfDrawnRows / (seen.cut ? 2 : 1)) return false;
    shows = true;
  }
  return shows;
}

TrackResult ScrollTracker::addFrame(const FrameView& frame, TrackerHint hint, long long atMs) {
  bool pagesBlank = false;
  if (!waiting_.empty() && atMs - waitingSince_ >= opts_.halfDrawnMs) placeWaiting(waitingSince_ + opts_.halfDrawnMs);
  if (!waiting_.empty() && frame.data && frame.width == width_ && frame.height == height_) {
    Signature cur;
    computeSignature(frame, opts_.cellPx, bandLo_, opts_.cellTexture, opts_.bandTexture, cur);
    // It may have nothing else to be placed by than the one that waits.
    pagesBlank = showsWaitingBlank(cur);
    if (pagesBlank) {
      placeWaiting(atMs);
    } else {
      // The same view again says nothing about the one that waits. Neither does
      // one without anything drawn, but for a header that stays.
      const Blank& b = waitingBlank_[waitingBlank_[1].rows > 0];
      int y = 0;
      while (y < height_ && (blankRow(cur, y, b) || rowStays(cur, *waitingSig_, y))) ++y;
      if (y == height_) {
        TrackResult r;
        r.reason = SkipReason::HalfDrawn;
        r.position = lastPos_;
        r.state = state_;
        return r;
      }
    }
  }
  if (!waiting_.empty()) {
    // Dropped: the page may have moved in it too.
    waiting_ = {};
    ++framesSincePlaced_;
    hintKnown_ = false;
  }
  const TrackResult r = place(frame, hint, atMs, !pagesBlank && !hint.known && !hint.driven && atMs >= 0);
  if (r.reason == SkipReason::HalfDrawn) {
    waiting_.resize(size_t(width_) * height_ * 4);
    for (int y = 0; y < height_; ++y) std::memcpy(&waiting_[size_t(y) * width_ * 4], frame.row(y), size_t(width_) * 4);
    if (waitingSince_ < 0) waitingSince_ = atMs;
  } else {
    waitingSince_ = -1;
  }
  return r;
}

void ScrollTracker::placeWaiting(long long atMs) {
  if (waiting_.empty()) return;
  const auto frame = std::exchange(waiting_, {});
  waitingSince_ = -1;
  waitingOffered_ = true;
  waited_ = place({frame.data(), width_, height_, std::ptrdiff_t(width_) * 4}, {}, atMs, false);
}

FrameView ScrollTracker::onSameRows(const FrameView& given) {
  const Signature& cur = *work_;
  const size_t bytes = size_t(width_) * 4;
  if (hasFrame_) {
    // The same screen again, or most of it: what was found for it holds.
    int shown = 0, changed = 0;
    for (int y = 0; y < height_; ++y) {
      const uint16_t *a = cur.cellRow(y), *t = cur.cellTexRow(y), *was = &given_[size_t(y) * cells_];
      int n = 0, other = 0;
      for (int c = cellLo_; c < cellHi_; ++c) {
        n += t[c] != 0;
        other += t[c] && a[c] != was[c];
      }
      shown += n > 0;
      changed += 8 * other > n;
    }
    if (4 * changed >= shown) {
      std::vector<uint8_t> hidden = excl_;
      for (size_t i = 0; i < hidden.size(); ++i) hidden[i] |= exclRef_[i];
      shift_ = unevenLines({{cur.cell.data(), cur.cellTex.data(), height_, cells_},
                            {last_->cell.data(), last_->cellTex.data(), height_, cells_}, lastGiven_.data(), given_.data()},
                           cellLo_, cellHi_, hidden, closed_, opts_.blockRows);
      if (shift_ && shift_->gone >= 0) {
        const long long row = takenPos_ ? lastPos_ + shift_->offset + shift_->gone - *takenPos_ : -1;
        if (row < 0 || row >= height_) {
          shift_->gone = -1;
        } else {
          goneRow_.assign(&taken_[size_t(row) * bytes], &taken_[size_t(row) * bytes] + bytes);
          const size_t block = size_t(row / opts_.blockRows) * cells_;
          for (int c = 0; c < cells_; ++c)
            shift_->stays[size_t(shift_->gone) * cells_ + c] |= shift_->stays[size_t(row) * cells_ + c] | hidden[block + c] | closed_[block + c];
        }
      }
    }
  }
  given_ = cur.cell;
  if (!shift_) return given;
  taken_.resize(bytes * size_t(height_));
  const FrameView frame = straighten(given);
  computeSignature(frame, opts_.cellPx, bandLo_, opts_.cellTexture, opts_.bandTexture, *work_);
  return frame;
}

FrameView ScrollTracker::straighten(const FrameView& given) {
  const size_t bytes = size_t(width_) * 4;
  straight_.resize(bytes * size_t(height_));
  for (int y = 0; y < height_; ++y) {
    uint8_t* out = &straight_[size_t(y) * bytes];
    const bool gone = y == shift_->gone;
    const int from = gone ? y : std::clamp(y + shift_->from[size_t(y)], 0, height_ - 1);
    std::memcpy(out, gone ? goneRow_.data() : given.row(from), bytes);
    if (from == y && !gone) continue;
    // What stays on the screen didn't move with the lines. For a cell shared
    // with a dynamic edge mark (#3257), leave its page-side sub-pixels
    // straightened with the page.
    const uint8_t *here = &shift_->stays[size_t(y) * cells_], *there = &shift_->stays[size_t(from) * cells_];
    for (int c = 0; c < cells_; ++c) {
      if (!here[c] && !there[c]) continue;
      const int x0 = c * opts_.cellPx, x1 = std::min(width_, x0 + opts_.cellPx);
      int keepLo = x0, keepHi = x1;
      for (const PaneEdge& e : paneEdges_)
        if (e.dynamic && e.sharedCell == c && e.xFrom < e.xTo && e.dir > 0)
          keepHi = std::min(keepHi, e.xFrom);
      if (keepLo < keepHi)
        std::memcpy(out + size_t(keepLo) * 4, given.row(y) + size_t(keepLo) * 4, size_t(keepHi - keepLo) * 4);
    }
  }
  return {straight_.data(), width_, height_, std::ptrdiff_t(bytes)};
}

TrackResult ScrollTracker::place(const FrameView& given, TrackerHint hint, long long atMs, bool mayWait) {
  FrameView frame = given;
  TrackResult r;
  const bool hadRecovery = pendingRecovery_;
  pendingRecovery_ = false;
  ++totals_.frames;
  frameAt_ = atMs;
  // A frame narrower than two cells or lower than two block rows is too small
  // to track (the bottommost frame's copy starts a block row above its middle).
  if (finished_ || !frame.data || frame.width < 2 * opts_.cellPx || frame.height < 2 * opts_.blockRows ||
      (hasFrame_ && (frame.width != width_ || frame.height != height_))) {
    ++totals_.invalid;
    r.status = TrackStatus::Invalid;
    r.state = state_;
    return r;
  }
  if (capped_) {
    r.status = TrackStatus::CapReached;
    r.state = state_ = TrackState::Capped;
    return r;
  }
  if (!hasFrame_) {
    width_ = frame.width;
    height_ = frame.height;
    cells_ = (width_ + opts_.cellPx - 1) / opts_.cellPx;
    const int side = int(std::lround(opts_.sideMarginFraction * width_));
    cellLo_ = std::min(cells_ - 1, (side + opts_.cellPx - 1) / opts_.cellPx);
    cellHi_ = std::max(cellLo_ + 1, (width_ - side) / opts_.cellPx);
    const int n = cellHi_ - cellLo_, B = std::min(opts_.bands, n);
    bandLo_.resize(size_t(B) + 1);
    for (int b = 0; b <= B; ++b) bandLo_[size_t(b)] = cellLo_ + b * n / B;
    blockRowCount_ = (height_ + opts_.blockRows - 1) / opts_.blockRows;
    // A band averages more pixels than a cell, so the same picture drawn
    // again differs less in it: its tolerance is the cell's, scaled by the
    // square root of their widths, and no less than bandTolerance.
    bandTol_ = std::max(opts_.bandTolerance,
                        int(std::lround(opts_.cellTolerance * std::sqrt(double(B) / double(std::max(1, n))))));
    const size_t blocks = size_t(blockRowCount_) * cells_;
    stayed_.assign(blocks, 0);
    wandering_.assign(blocks, 0);
    everWandering_.assign(blocks, 0);
    wanderingMinPos_.assign(blocks, 0);
    wanderingMaxPos_.assign(blocks, 0);
    wanderingEdgePos_.assign(blocks, 0);
    wanderingPage_.assign(blocks, 0);
    wanderingEdge_.assign(blocks, 0);
    pageMoved_.assign(blocks, 0);
    pinned_.assign(blocks, 0);
    closed_.assign(blocks, 0);
    stillNow_.assign(blocks, 0);
    closed16_.assign(blocks, 0);
    blocked_.assign(blocks, 0);
    thinStayed_.assign(blocks, 0);
    weakHold_.assign(blocks, 0);
    ghost_.assign(blocks, 0);
    proofAt_.assign(blocks, 0);
    textAt_.assign(blocks, 0);
    textOn_.assign(blocks, 0);
    pageRows_.assign(size_t(blockRowCount_), 0);
    exclRef_.assign(blocks, 0);
    released_.assign(blocks, 0);
    picAt_.assign(blocks, 0);
    pinPic_.assign(size_t(height_) * cells_, 0);
    pinTex_.assign(size_t(height_) * cells_, 0);
    bandPinned16_.assign(size_t(blockRowCount_) * B, 0);
    staticCols_.resize(size_t(cells_));
    std::iota(staticCols_.begin(), staticCols_.end(), 0);
    watchCols_ = staticCols_;
    staticRuns();
    colChanged_.assign(size_t(cells_), 0);
    colArrived_.assign(size_t(cells_), 0);
    everChanged_.assign(size_t(height_) * cells_, 0);
    changedNow_.assign(blocks, 0);
    pxChanged_.assign(size_t(width_), 0);
    rowChanged_.assign(size_t(height_), 0);
    store_->init(cells_, B);
    applyExcluded();
  }
  newest_ = nullptr;
  computeSignature(frame, opts_.cellPx, bandLo_, opts_.cellTexture, opts_.bandTexture, *work_);
  if (mayWait && hasFrame_ && looksHalfDrawn(*work_)) {
    // Until it is placed the frame counts for nothing: what was known before it still is.
    std::swap(waitingSig_, work_);
    waitingOffered_ = false;
    pendingRecovery_ = hadRecovery;
    --totals_.frames;
    r.reason = SkipReason::HalfDrawn;
    r.position = lastPos_;
    r.state = state_;
    return r;
  }
  frame = onSameRows(given);
  Signature& cur = *work_;
  noteSteady(cur);
  r.texturedRows = texturedRowCount(cur);
  ++framesSincePlaced_;
  // A hint further than a few frame heights says nothing the search could
  // use: offsets, their sum and the uncertainty are kept within four frame
  // heights, so that no arithmetic on them overflows.
  const long long room = 4LL * frame.height;
  if (hint.known) {
    hintSum_ = std::clamp(hintSum_ + std::clamp<long long>(hint.offset, -room, room), -room, room);
    hintUnc_ = std::min(room, hintUnc_ + std::clamp<long long>(hint.uncertainty, 0, room));
  } else {
    hintKnown_ = false;
  }
  if (!hasFrame_) {
    firstPrint_.resize(size_t(height_) * cells_);
    staticPx_.resize(size_t(width_) * height_ * 4);
    for (int y = 0; y < height_; ++y) {
      for (int c = 0; c < cells_; ++c) firstPrint_[size_t(y) * cells_ + c] = printAt(frame.row(y), c);
      std::memcpy(&staticPx_[size_t(y) * width_ * 4], frame.row(y), size_t(width_) * 4);
    }
    exclWas_ = excl_;
    placeFrame(frame, cur, nullptr, 0, 0, r);
    prevIsLast_ = true;
    prevPos_ = 0;
    prevHasPos_ = true;
    prevPlaceKnown_ = true;
    prevViewMoved_ = false;
    r.confidence = 1;
    settledAt_ = frameAt_;
    r.state = state_ = TrackState::Following;
    return r;
  }
  const Signature& ref = *last_;
  computeExcluded(cur, ref, lastPos_);
  const bool hinted = hintKnown_;
  const int expected = hinted ? int(hintSum_)
                              : int(std::lround(std::clamp(velocity_ * framesSincePlaced_, -double(room), double(room))));
  const int uncertainty = hinted ? int(hintUnc_ + std::lround(0.08 * std::abs(hintSum_))) + 2
                                 : std::max(6, int(std::lround(0.25 * std::abs(expected))));
  r.expected = expected;
  r.hinted = hinted;
  double share = 0;
  struct ObservedPair {
    long long aPos = 0, bPos = 0;
  };
  std::vector<ObservedPair> observedPairs;
  bool observedMarked = false;
  // The pair's pick was a look-alike of the page: where the image's check then
  // refuses a place too, the frame says nothing about what changes in place
  // there, and is not remembered as standing there.
  bool lookAlikeRefused = false;
  // The frame is the page drawn anew where it rests (stillFrame's redrawn), and
  // whether it looked so at first: a movement that fits better clears `redrawn`.
  bool redrawn = false, drawnAnew = false;
  const auto observeOnce = [&](const Signature& a, const Signature& b, long long aPos, long long bPos,
                               const std::vector<Candidate>* cs, int pk, bool verify) {
    if (observedMarked) return false;
    for (const ObservedPair& p : observedPairs)
      if (p.aPos == aPos && p.bPos == bPos) return false;
    observedPairs.push_back({aPos, bPos});
    const bool marked = observeDynamic(a, b, aPos, bPos, cs, pk, verify);
    observedMarked |= marked;
    return marked;
  };
  const bool lostManual = state_ == TrackState::Lost && !hinted;
  const auto skip = [&](SkipReason reason) {
    r.status = TrackStatus::Skipped;
    r.reason = reason;
    r.position = lastPos_;
    ++totals_.skipped;
    ++skipRun_;
    ++skipsSincePlaced_;
    totals_.longestSkipRun = std::max(totals_.longestSkipRun, skipRun_);
    r.state = state_ = skipRunLost() ? TrackState::Lost : state_;
    return r;
  };
  // Whether the frame disagrees with the last one in most strips of 64 lines where
  // it is, so that a row of a list fits into each, on every textured cell outside pinned blocks. The pair's own tally leaves
  // out the cells that stayed where they were, so it would find every changed row
  // disagreeing.
  const auto changedInMostRows = [&] {
    const int H = cur.h, C = cur.cells, lo = cellLo_, n = cellHi_ - cellLo_;
    // Not where everything only sits up to a pixel higher or lower, as Dolphin's
    // icons do in every row when a smooth scroll ends. In one of the two frames a
    // line is then a mix of the same line and the next one, or the one before, in
    // the other frame. `mixed` has a bit for each of the four ways while it holds.
    const auto between = [&](unsigned v, unsigned a, unsigned b) {
      const unsigned tol = unsigned(opts_.cellTolerance);
      return v + tol >= std::min(a, b) && v <= std::max(a, b) + tol;
    };
    const auto settled = [&](int y, unsigned mixed) {
      const uint16_t* pin = &closed16_[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1)) * size_t(C)];
      const int next[] = {std::max(0, y - 1), std::min(H - 1, y + 1)};
      for (int c = cellLo_; c < cellHi_ && mixed; ++c) {
        if (pin[c] || !(cur.cellTexRow(y)[c] | ref.cellTexRow(y)[c])) continue;
        const unsigned now = cur.cellRow(y)[c], was = ref.cellRow(y)[c];
        if (absDiff(now, was) <= unsigned(opts_.cellTolerance)) continue;
        for (int k : {0, 1}) {
          if (!between(now, was, ref.cellRow(next[k])[c])) mixed &= ~(1u << k);
          if (!between(was, now, cur.cellRow(next[k])[c])) mixed &= ~(4u << k);
        }
      }
      return mixed;
    };
    constexpr int kStrip = 2 * kTileRows;
    std::vector<uint8_t> rows(size_t((H + kStrip - 1) / kStrip), 0);
    unsigned mixed = 0;
    for (int y = 0; y < H; ++y) {
      if (y % kStrip == 0) mixed = 15;
      const int brow = std::min(y / opts_.blockRows, blockRowCount_ - 1);
      unsigned differ = 0, inf = 0, agree = 0;
      stillCounts(cur.cellRow(y) + lo, ref.cellRow(y) + lo, cur.cellTexRow(y) + lo, ref.cellTexRow(y) + lo,
                  &closed16_[size_t(brow) * C + lo], n, unsigned(opts_.cellTolerance), differ, inf, agree);
      if (agree < inf && mixed) mixed = settled(y, mixed);
      if (inf) rows[size_t(y / kStrip)] = mixed ? 1 : 2;
    }
    return disagreesInMostRows(rows);
  };
  // Standing still is a step of 0, and on a page that repeats it needs the same
  // proof as another: a folder of numbered files moved by two of its rows, which
  // come in two shades, looks at rest in 0.91 of its cells and more, but for each
  // row's number (#3474). A caret or a clock changes one place, not most rows. A
  // page drawn anew at rest changes most rows, too, but in more of their cells.
  std::optional<bool> repeatsAtRest;
  const auto restsOnRepeats = [&] {
    if (hinted || share >= 1.0 || (drawnAnew && share < opts_.acceptCellsStrong)) return false;
    if (!repeatsAtRest) repeatsAtRest = changedInMostRows() && overlapRepeats(cur, ref, 0);
    return *repeatsAtRest;
  };
  const auto noMovement = [&](bool still) {
    // An unproved change in place must not reset a lost run (#1847).
    if (lostManual && (!still || share < opts_.stillShare || recoveryConflict(cur, lastPos_))) {
      prevViewMoved_ = false;
      prevHasPos_ = false;
      return skip(SkipReason::Ambiguous);
    }
    if (restsOnRepeats()) return skip(SkipReason::Ambiguous);
    // A frame that stood still, or in which only a box moved (an inner
    // scroll area under the pointer): the page is where it was and this
    // frame is its latest picture, so that what changes in place (a video,
    // an inner scroll area) is compared with how it looks now, not frames
    // ago. A frame in which nothing could be proved while most of it stood
    // still is not made the reference, and what was expected since the last
    // placed frame stays: if the page did move after all, the next frame is
    // placed against the last placed one, never off by this frame's movement.
    if (prevHasPos_ && prevPos_ == lastPos_ && prevSig())
      observeOnce(cur, *prevSig(), lastPos_, lastPos_, nullptr, -1, !still || redrawn);
    if (still) {
      std::swap(last_, work_);
      lastGiven_ = given_;
      newest_ = &cur;
      exclRef_ = excl_;
      prevIsLast_ = true;
      prevPos_ = lastPos_;
      prevHasPos_ = true;
      prevPlaceKnown_ = true;
      prevViewMoved_ = false;
      framesSincePlaced_ = 0;
      skipsSincePlaced_ = 0;
      hintSum_ = 0;
      hintUnc_ = 0;
      hintKnown_ = true;
      velocity_ = 0;
    } else {
      // A hinted jump that leaves less than half a frame in common has not
      // proved where this frame is. Keeping it at lastPos_ as the previous
      // anchor lets a later sparse stripe alias place against that invented
      // position (#2708, consolidated #2720).
      const bool insufficientHintOverlap = hinted && 2 * std::abs(expected) > height_;
      newest_ = &cur;
      if (insufficientHintOverlap) {
        prevIsLast_ = false;
        prevHasPos_ = false;
        prevViewMoved_ = false;
      } else {
        std::swap(prev_, work_);
        prevIsLast_ = false;
        prevPos_ = lastPos_;
        prevHasPos_ = true;
        prevPlaceKnown_ = true;
        prevViewMoved_ = false;
      }
      r.hintsKept = true;
    }
    r.status = TrackStatus::NoMovement;
    r.position = lastPos_;
    r.confidence = share;
    ++totals_.noMovement;
    skipRun_ = 0;
    settledAt_ = frameAt_;
    r.state = state_ = TrackState::Following;
    return r;
  };
  // The page drawn anew where it rests is the same picture: it becomes the
  // reference like a still frame, so the next movement is matched against
  // how the page looks now. Kept as an unproved frame, the next frames (drawn
  // the new way and moving) matched neither it nor the image, and the capture
  // lost the page at its last step (#1537's A-first row on Aurora and Mint).
  // Its changes are no playing video: only a verified look may mark them.
  bool still = stillFrame(cur, ref, lastPos_, &share, &redrawn);
  drawnAnew = redrawn;
  still = still || redrawn;
  // Still, unless the frame was not quite the same picture and a movement
  // explains it better: content that nearly repeats at the step's distance
  // (a pull request's table of near-equal rows, moved by two of them, 68
  // rows, looked still to 0.97 of its cells; the position stayed and every
  // later frame was off by the step, #1515's acceptance on Cinnamon).
  bool stillish = still && (!hinted || std::abs(expected) <= uncertainty);
  const auto fitsStep = [&](int d) {
    // A snap may arrive ahead of the timing hint, but only whole
    // notches from the last successful wheel send can explain it.
    return std::abs(d - expected) <= uncertainty ||
           (expected >= 0 && d > expected && hint.notchPixels > 0 &&
            d % hint.notchPixels == 0 && d / hint.notchPixels <= hint.sentNotches);
  };
  int mark = 0;
  if (!skipRun_ && share >= kStillSure && share < 1.0) {
    mark = markShift(cur, ref);
    if (hinted && !fitsStep(mark)) mark = 0;
  }
  // The page may still be found at another step.
  if (still && restsOnRepeats()) still = stillish = redrawn = false;
  if (stillish && share >= kStillSure && !mark) return noMovement(true);
  std::vector<Candidate> cands = searchPair(cur, ref, expected);
  // Only drawn anew, not still at the cell tolerance: a movement that agrees
  // clearly better than standing still is the page's. Soft text scrolled a
  // pixel a frame agrees in place within the redraw tolerance too; made the
  // reference every frame, the steps never added up to a placeable move and
  // the page stood still in the image (#1747's round 11).
  if (redrawn)
    for (const Candidate& c : cands)
      if (c.d != 0 && c.cells >= share + kStillMargin) {
        still = stillish = redrawn = false;
        break;
      }
  bool byExp = false;
  SkipReason why = SkipReason::None;
  int unexplainedPick = -1;
  const bool dropPhantom = share < opts_.stillFallback;
  int pick = decide(cands, expected, uncertainty, hinted, &byExp, &why, &unexplainedPick, dropPhantom, &cur, &ref);
  // The pair refused a tie that holds a place agreeing in every cell: the
  // place is known to the pair, beyond what the image holds yet. Set again
  // where the pair is decided again (after marking changing bands).
  bool exactTieRefused = false;
  const auto noteExactTie = [&] {
    exactTieRefused = pick < 0 && why == SkipReason::Ambiguous &&
                      std::any_of(cands.begin(), cands.end(), [](const Candidate& c) { return c.accepted && c.cells >= 1.0; });
  };
  noteExactTie();
  // A list under a resting pointer: nothing fits it exactly before the lit row is left
  // out. Then one step has to, in its cells and in its bands, and no other nearly.
  std::vector<uint8_t> litRows[2];  // of a step found with the lit row in, see cachedRepeats
  int litStep = 0;
  if (!mark && (pick < 0 || cands[size_t(pick)].cells < 1.0 || cands[size_t(pick)].bands < 1.0) &&
      leaveOutRowInFront(cur, ref)) {
    std::vector<Candidate> open = searchPair(cur, ref, expected);
    bool ob = false;
    SkipReason ow = SkipReason::None;
    int op = decide(open, expected, uncertainty, hinted, &ob, &ow, nullptr, dropPhantom, &cur, &ref);
    // A page that scrolls on at the same pace keeps its step, unless one that fits is as
    // near to it. Auto-scroll knows how far it went.
    const auto paced = [&](const Candidate& c) { return (!byExp && !hinted) || std::abs(c.d - expected) <= uncertainty; };
    // As in wholeRescue: a few rows, or stripes whose edges disagree, say nothing.
    const auto nearly = [&](const Candidate& c) {
      return std::min(c.cells, c.bands) >= kFitsNearlyAll && c.rows >= opts_.minEvidenceRows &&
             !(dropPhantom && c.edgeKept < 0.50);
    };
    // Where little of the picture changed, as in a list on one shade, none is accepted
    // yet (wholeRescue does that further down).
    const bool accepted = std::any_of(open.begin(), open.end(), [&](const Candidate& c) { return c.accepted && nearly(c); });
    int fits = -1, others = 0, unaccepted = 0;
    for (size_t i = 0; i < open.size(); ++i) {
      if (!nearly(open[i])) continue;
      if (open[i].accepted != accepted) {
        ++unaccepted;
        continue;
      }
      others += fits >= 0;
      fits = int(i);
    }
    const bool one = fits >= 0 && !others && !unaccepted &&
                     std::min(open[size_t(fits)].cells, open[size_t(fits)].bands) >= kFitsAll;
    // With a hint, choose() has its own reasons to refuse a tie (#2708).
    if (one && accepted && !hinted && op < 0 && ow == SkipReason::Ambiguous) {
      op = fits;
      ow = SkipReason::None;
    }
    // A step that already agreed in every cell stays as it was found, with those rows in.
    const bool found = one && pick >= 0 && cands[size_t(pick)].cells >= 1.0 && cands[size_t(pick)].d == open[size_t(fits)].d;
    if (one && !found && op == (accepted ? fits : -1) && paced(open[size_t(fits)])) {
      cands = std::move(open);
      pick = op;
      byExp = ob;
      why = ow;
      unexplainedPick = -1;
      noteExactTie();
    } else {
      if (found) {
        std::swap(litRows, front_);
        litStep = open[size_t(fits)].d;
      }
      computeExcluded(cur, ref, lastPos_);
      // Several fit, and what was found with the lit row is none of them.
      const auto better = [&](const Candidate& c) { return nearly(c) && paced(c); };
      const auto same = [&](const Candidate& c) { return nearly(c) && c.d == cands[size_t(pick)].d; };
      if (others && pick >= 0 && std::any_of(open.begin(), open.end(), better) && std::none_of(open.begin(), open.end(), same)) {
        pick = -1;
        byExp = false;
        why = SkipReason::Ambiguous;
        for (Candidate& c : cands) c.accepted = false;
        exactTieRefused = true;
      }
    }
  }
  if (mark) {
    Tally bands, cells;
    bandTally(cur, ref, mark, bands);
    cellTally(cur, ref, mark, cells);
    pick = int(cands.size());
    Candidate& c = cands.emplace_back();
    c.d = mark;
    judge(c, bands, cells, std::max(0, -mark), std::min(height_, height_ - mark));
    byExp = false;
    why = SkipReason::None;
  }
  long long refusedCandPos = 0;
  bool refusedKnown = false;  // refusedCandPos was found in the image (or derives from a place that was)
  bool hasRefusedCand = false;
  bool refusedUnexplained = false;  // that place came from an unexplained probe, not the image check
  bool dynWarmupRecovery = false;  // observeDynamic just proved a live video after a single warmup skip (#2510)
  // A large playing video (>50% of shown tiles) can lower coarseShare below
  // coarseFloor (0.30) or make decide() reject a strong pair match as
  // unexplained before those page bands are marked dynamic. Retry at a lower
  // floor against ref (and, when a consecutive skipped frame has a candidate
  // offset, against prev_) so consecutive moving frames establish the offset
  // from the surrounding page, mark the changing bands dynamic, and re-decide
  // (#1537, #2510).
  const bool noMatch = why == SkipReason::NoMatch ||
                       (why == SkipReason::NoEvidence && texturedRows_.back() >= 4 * opts_.minEvidenceRows &&
                        texturedRowCount(ref) >= 4 * opts_.minEvidenceRows);
  // A step that fits with the lit row left out needs no video marked: wholeRescue has it.
  const bool maybeVideo = noMatch && front_[0].empty();
  // The lower floor is only a probe for dynamic content. Its candidates
  // can be accepted under looser area rules, which would hide them from
  // wholeRescue below even if the probe marked nothing (#2626).
  std::vector<Candidate> retry;
  if (pick < 0 && maybeVideo && unexplainedPick < 0 && !viewMoved_) {
    std::vector<Candidate> lowCands = searchPair(cur, ref, expected, std::min(opts_.minArea, 0.08));
    bool lb = false;
    SkipReason lw = SkipReason::None;
    int lowUnexp = -1;
    const int lowPick = decide(lowCands, expected, uncertainty, hinted, &lb, &lw, &lowUnexp, dropPhantom, &cur, &ref);
    const int idx = lowUnexp >= 0 ? lowUnexp : lowPick;
    if (idx >= 0) {
      const Candidate& lc = lowCands[size_t(idx)];
      const bool lowAreaOk = lc.area >= opts_.minArea ||
                             (lc.bandsKept >= 0.90 && lc.cellsKept >= 0.85 && !repeatingMatch(cur, lc));
      if (lowAreaOk) {
        retry = std::move(lowCands);
        unexplainedPick = idx;
      }
    }
  }
  if (pick < 0 && maybeVideo && unexplainedPick >= 0) {
    const auto& probe = retry.empty() ? cands : retry;
    const int ud = probe[size_t(unexplainedPick)].d;
    const long long upos = lastPos_ + ud;
    const bool usePrev = prevHasPos_ && prevSig();
    const Signature* other = usePrev ? prevSig() : &ref;
    const long long otherPos = usePrev ? prevPos_ : lastPos_;
    const bool otherViewMoved = usePrev ? prevViewMoved_ : viewMoved_;
    // Not once the page is lost (here and in the two retries for a refused
    // place below): the page may be anywhere by then, and the candidate is a
    // guess that agrees only as look-alikes do (a pull request's tables of
    // near-equal rows). Its marks repainted verified text with what a later
    // frame showed over those rows: GitHub's sticky header over a commit
    // hash, once the page was found again (#1795). A playing video is met
    // while following, as the retry at rest below has it.
    if (!otherViewMoved && state_ != TrackState::Lost &&
        observeOnce(cur, *other, upos, otherPos, &probe, unexplainedPick, true)) {
      if (skipRun_ <= 1) dynWarmupRecovery = true;
      computeExcluded(cur, ref, lastPos_);
      cands = searchPair(cur, ref, expected);
      pick = decide(cands, expected, uncertainty, hinted, &byExp, &why, nullptr, dropPhantom, &cur, &ref);
      noteExactTie();
      if (pick < 0 && why == SkipReason::NoMatch) {
        refusedCandPos = upos;
        hasRefusedCand = true;
        refusedUnexplained = true;
      }
    } else {
      refusedCandPos = upos;
      hasRefusedCand = true;
      refusedUnexplained = true;
    }
  } else if (pick < 0 && maybeVideo && unexplainedPick < 0 && !prevViewMoved_ && prevHasPos_ && !prevIsLast_ && prevSig()) {
    computeExcluded(cur, *prevSig(), prevPos_);
    std::vector<Candidate> prevCands = searchPair(cur, *prevSig(), 0, std::min(opts_.minArea, 0.10));
    bool pb = false;
    SkipReason pw = SkipReason::None;
    int prevUnexp = -1;
    double prevShare = 0;
    stillFrame(cur, *prevSig(), prevPos_, &prevShare);
    const int prevPick = decide(prevCands, 0, uncertainty, false, &pb, &pw, &prevUnexp, prevShare < opts_.stillFallback);
    int pIdx = prevPick >= 0 ? prevPick : prevUnexp;
    if (pIdx >= 0) {
      const Candidate& pc = prevCands[size_t(pIdx)];
      if (pc.area < opts_.minArea && (pc.bandsKept < 0.90 || pc.cellsKept < 0.85 || repeatingMatch(cur, pc))) pIdx = -1;
    }
    bool marked = false;
    long long upos = 0;
    if (pIdx >= 0) {
      upos = prevPos_ + prevCands[size_t(pIdx)].d;
      refusedKnown = prevPlaceKnown_;
      // Once lost, only from a place the image lookup found (#1795).
      if (state_ != TrackState::Lost || prevPlaceKnown_)
        marked = observeOnce(cur, *prevSig(), upos, prevPos_, &prevCands, pIdx, true);
    }
    computeExcluded(cur, ref, lastPos_);
    if (marked) {
      if (state_ != TrackState::Lost && skipRun_ <= 1) dynWarmupRecovery = true;
      cands = searchPair(cur, ref, expected);
      pick = decide(cands, expected, uncertainty, hinted, &byExp, &why, nullptr, dropPhantom, &cur, &ref);
      noteExactTie();
      if (pick < 0 && why == SkipReason::NoMatch) {
        refusedCandPos = upos;
        hasRefusedCand = true;
        refusedUnexplained = true;
      }
    } else if (pIdx >= 0) {
      refusedCandPos = upos;
      hasRefusedCand = true;
      refusedUnexplained = true;
    }
  }
  // Preserve original hinted narrow-overlap ordering ahead of wholeRescue (#2510).
  if (hinted && pick < 0 && noMatch && !still &&
      std::min(height_ / 2, std::max(sliverRows(opts_, height_), 128)) > opts_.minOverlapRows) {
    std::vector<Candidate> narrow = searchNarrowOverlap(cur, ref, expected, true);
    // What the first look found stays in the comparison: refused there, the
    // page's own step still says that a look-alike in a sliver is none (#3152).
    for (const Candidate& c : cands)
      if (std::none_of(narrow.begin(), narrow.end(), [&](const Candidate& n) { return n.d == c.d; })) {
        narrow.push_back(c);
        narrow.back().extra = true;
      }
    bool nb = false;
    SkipReason nw = SkipReason::None;
    const int np = decide(narrow, expected, uncertainty, hinted, &nb, &nw, nullptr, dropPhantom, &cur, &ref);
    if (np >= 0) {
      cands = std::move(narrow);
      pick = np;
      byExp = nb;
      why = SkipReason::None;
    }
  }
  // The columns a candidate moves in: a look-alike of the page moves in
  // the page's columns, a side bar at its own pace in others.
  const auto sameColumns = [&](const Candidate& a, const Candidate& b) {
    const int B = int(bandLo_.size()) - 1;
    int both = 0, inA = 0, inB = 0;
    for (int k = 0; k < B; ++k) {
      bool ca = false, cb = false;
      for (size_t t = size_t(k); t < a.moving.size() && !ca; t += size_t(B)) ca = a.moving[t] == 1;
      for (size_t t = size_t(k); t < b.moving.size() && !cb; t += size_t(B)) cb = b.moving[t] == 1;
      both += ca && cb;
      inA += ca;
      inB += cb;
    }
    return inA > 0 && inB > 0 && 2 * both >= std::min(inA, inB);
  };
  std::vector<std::pair<int, double>> pairShareCache;
  const auto cachedPairShare = [&](int step) {
    for (const auto& [k, v] : pairShareCache)
      if (k == step) return v;
    double v = 0.0;
    if (step != 0) overlapRepeats(cur, ref, step, &v);
    pairShareCache.emplace_back(step, v);
    return v;
  };
  // Snapshot initially accepted pair candidates by value so joint-frame peer
  // lookup stays independent of later pruning or insertions in `cands`.
  std::vector<Candidate> peerPool;
  for (const Candidate& c : cands)
    if (c.accepted) peerPool.push_back(c);
  std::vector<std::pair<int, bool>> repeatCache;
  std::vector<std::pair<int, bool>> jointRepeatCache;
  // The only step that fits, with the lit row in and without it, has to repeat both ways.
  const auto repeats = [&](int step, const std::vector<int>* peers) {
    bool v = overlapRepeats(cur, ref, step, nullptr, peers);
    if (v && step == litStep) {
      std::swap(litRows, front_);
      v = overlapRepeats(cur, ref, step, nullptr, peers);
      std::swap(litRows, front_);
    }
    return v;
  };
  const auto cachedRepeats = [&](int step, bool joint = false) {
    if (step == 0) return false;
    auto& cache = joint ? jointRepeatCache : repeatCache;
    for (const auto& [k, v] : cache)
      if (k == step) return v;
    if (!joint) {
      const bool v = repeats(step, nullptr);
      cache.emplace_back(step, v);
      return v;
    }
    for (const auto& [k, v] : repeatCache)
      if (k == step && v) {
        cache.emplace_back(step, true);
        return true;
      }
    std::vector<int> peers;
    if (!peerPool.empty()) {
      const Candidate* selfCand = nullptr;
      for (const Candidate& c : cands)
        if (c.d == step) {
          selfCand = &c;
          break;
        }
      if (selfCand) {
        for (const Candidate& pc : peerPool) {
          if (pc.d == 0 || pc.d == step || std::abs(pc.d) >= std::abs(step)) continue;
          if (!sameColumns(pc, *selfCand)) continue;
          if (std::find(peers.begin(), peers.end(), pc.d) == peers.end()) peers.push_back(pc.d);
        }
      }
    }
    const bool v = repeats(step, peers.empty() ? nullptr : &peers);
    cache.emplace_back(step, v);
    return v;
  };
  const auto clearRepeatCache = [&]() {
    pairShareCache.clear();
    repeatCache.clear();
    jointRepeatCache.clear();
  };
  // After pruning a repeating match, refuse a survivor when another accepted
  // non-repeating match in the same columns covers a strictly larger overlap
  // (e.g., a stationary hover highlight making a wrong offset look unique while
  // lowering the true larger-overlap match's cell score, #2703).
  const auto largerNonRepeatingInCols = [&](const Candidate& survivor) {
    for (const Candidate& c : cands) {
      if (!c.accepted || c.d == survivor.d || std::abs(c.d) >= std::abs(survivor.d)) continue;
      if (sameColumns(c, survivor) && !cachedRepeats(c.d)) return true;
    }
    return false;
  };
  // An overlap shorter than two periods cannot prove that it repeats, so a
  // survivor beats a pruned repeating match only by covering a strictly larger
  // overlap or agreeing clearly better in colour-aware overlap comparison (#2703).
  const auto outranks = [&](int step, int repeating) {
    return std::abs(step) < std::abs(repeating) || cachedPairShare(step) > cachedPairShare(repeating) + 0.002;
  };
  std::vector<int> prunedSteps;
  const auto outranksPruned = [&](int step) {
    return std::all_of(prunedSteps.begin(), prunedSteps.end(), [&](int r) { return outranks(step, r); });
  };
  // Without a wheel hint, a match whose entire overlap repeats verbatim inside
  // `cur` or `ref` cannot uniquely place the frame (#2703). Keep a byExp pick
  // when steady scrolling broke a tie unless the byExp pick repeats while a
  // tied same-column rival in the same direction (at least kSamePlaceRows)
  // covering a strictly larger overlap is non-repeating, near-exact (>= 0.998),
  // and clearly better (> pShare + 0.002) in colour-aware overlap agreement.
  // Reject repeating picks without letting a weaker candidate win; a tied
  // non-repeating candidate in the same columns (or wholeRescue below) may
  // still resolve the move if unique, outranking every pruned repeating match,
  // and uncontested by a larger-overlap non-repeating match in the same
  // columns.
  const auto expMayStand = [&]() {
    if (!byExp || pick < 0) return false;
    const Candidate& p = cands[size_t(pick)];
    bool rival = false;
    for (const Candidate& c : cands)
      rival |= c.accepted && c.d != p.d && c.cells >= p.cells - opts_.tieCells && sameColumns(c, p);
    if (!rival) return true;
    const double pShare = cachedPairShare(p.d);
    if (pShare >= 0.998 || !cachedRepeats(p.d)) return true;
    for (const Candidate& c : cands)
      if (c.accepted && c.d != p.d && c.cells >= p.cells - opts_.tieCells && sameColumns(c, p) &&
          (c.d > 0) == (p.d > 0) && std::abs(c.d) >= kSamePlaceRows && std::abs(c.d) < std::abs(p.d) &&
          cachedPairShare(c.d) >= 0.998 && cachedPairShare(c.d) > pShare + 0.002 && !cachedRepeats(c.d))
        return false;
    return true;
  };
  bool repeatRejected = false;
  double repeatFloor = 0.0;
  if (!hinted && !mark && (pick >= 0 || why == SkipReason::Ambiguous) && !expMayStand()) {
    if (pick >= 0) {
      if (cachedRepeats(cands[size_t(pick)].d, true)) {
        const Candidate dropped = cands[size_t(pick)];
        const double baseFloor = dropped.cells;
        repeatRejected = true;
        repeatFloor = baseFloor;
        prunedSteps.push_back(dropped.d);
        cands[size_t(pick)].accepted = false;
        bool hasSameCol = false;
        for (Candidate& c : cands) {
          if (!c.accepted || !sameColumns(c, dropped) || c.cells < baseFloor - opts_.tieCells) continue;
          if (cachedRepeats(c.d, true)) {
            repeatFloor = std::max(repeatFloor, c.cells);
            prunedSteps.push_back(c.d);
            c.accepted = false;
          } else {
            hasSameCol = true;
          }
        }
        if (hasSameCol) {
          pick = decide(cands, expected, uncertainty, hinted, &byExp, &why, nullptr, dropPhantom);
          if (pick >= 0 && (!sameColumns(cands[size_t(pick)], dropped) ||
                            cands[size_t(pick)].cells < repeatFloor - opts_.tieCells ||
                            cachedRepeats(cands[size_t(pick)].d, true) || !outranksPruned(cands[size_t(pick)].d) ||
                            largerNonRepeatingInCols(cands[size_t(pick)]))) {
            pick = -1;
            byExp = false;
          }
        } else {
          pick = -1;
          byExp = false;
        }
        if (pick < 0) why = SkipReason::Ambiguous;
      }
    } else {
      double bestAcc = -1.0;
      for (const Candidate& c : cands)
        if (c.accepted) bestAcc = std::max(bestAcc, c.cells);
      if (bestAcc >= 0.0) {
        bool pruned = false;
        for (Candidate& c : cands) {
          if (!c.accepted || c.cells < bestAcc - opts_.tieCells) continue;
          if (cachedRepeats(c.d, true)) {
            prunedSteps.push_back(c.d);
            c.accepted = false;
            pruned = true;
          }
        }
        if (pruned) {
          repeatRejected = true;
          repeatFloor = bestAcc;
          pick = decide(cands, expected, uncertainty, hinted, &byExp, &why, nullptr, dropPhantom);
          if (pick >= 0 && (cands[size_t(pick)].cells < repeatFloor - opts_.tieCells ||
                            cachedRepeats(cands[size_t(pick)].d, true) || !outranksPruned(cands[size_t(pick)].d) ||
                            largerNonRepeatingInCols(cands[size_t(pick)]))) {
            pick = -1;
            byExp = false;
          }
          if (pick < 0) why = SkipReason::Ambiguous;
        }
      }
    }
  }
  // Content that repeats at the step's distance: what changed moved by d,
  // and what did not change looks the same where it was and where d puts it
  // (two rows of a table of near-equal rows), so it does not vote and the
  // movement covers too little of the frame to be accepted; the next frame,
  // the same picture as the reference, then looked still, and the page's
  // place stayed behind by d. A movement that the whole overlap agrees with,
  // every textured cell outside what is pinned, is the page's.
  // Also over a pick that agrees clearly less (another layer, a look-alike
  // of the moved rows that the coverage let through).
  // It must agree with the whole overlap in kWholeShare, and leave at most
  // half the disagreement that standing still leaves.
  // This tolerance applies only without a hint. Auto-scroll chooses among look-
  // alikes itself, and a ruler's near-equal numbered rows must not be taken
  // for a move by their period.
  const auto wholeAgrees = [&](int d) {
    if (hinted) return false;
    const double w = wholeCells(cur, ref, d);
    return w >= kWholeShare && w > share && 1.0 - w <= 0.5 * (1.0 - share);
  };
  const auto wholeRescue = [&](int over, bool* wholeAmbiguous = nullptr) {
    if (wholeAmbiguous) *wholeAmbiguous = false;
    int whole = -1;
    std::vector<int> rescued;
    std::vector<int> wholeRepeating;
    double bestRescued = -1.0;
    bool sawRepeating = false;
    for (size_t i = 0; i < cands.size(); ++i) {
      const Candidate& c = cands[i];
      if (c.accepted || (dropPhantom && c.edgeKept < 0.50) || c.cells < kWholeCells || c.bands < kWholeCells ||
          c.rows < opts_.minEvidenceRows)
        continue;
      // A snap can arrive before the animation hint catches up. With
      // a hint, rescue only a unique exact match across at least half
      // the frame, never a near-match at the period of repeating rows.
      if (hinted) {
        if ((pick >= 0 && cands[size_t(pick)].cells >= kWholeShare) || share >= kWholeCells ||
            2 * std::abs(c.d) > height_ ||
            c.cells != 1.0 || c.bands != 1.0 || wholeCells(cur, ref, c.d) != 1.0) continue;
        if (whole >= 0) return -1;
        whole = int(i);
        continue;
      }
      if (over >= 0 && c.cells < cands[size_t(over)].cells + kStillMargin &&
          !(std::abs(c.d) < std::abs(cands[size_t(over)].d) &&
            c.cells >= cands[size_t(over)].cells - opts_.tieCells &&
            cachedPairShare(cands[size_t(over)].d) < kWholeShare && cachedPairShare(c.d) >= kWholeCells))
        continue;
      if (repeatRejected && c.cells < repeatFloor - opts_.tieCells) continue;
      if (!wholeAgrees(c.d)) continue;
      if (cachedRepeats(c.d)) {
        sawRepeating = true;
        wholeRepeating.push_back(c.d);
        continue;
      }
      rescued.push_back(int(i));
      bestRescued = std::max(bestRescued, c.cells);
    }
    if (hinted) return whole;
    int top = -1, tied = 0;
    for (int idx : rescued) {
      if (cands[size_t(idx)].cells < bestRescued - opts_.tieCells) continue;
      if (top < 0 || cands[size_t(idx)].cells > cands[size_t(top)].cells) top = idx;
      ++tied;
    }
    if (tied == 1) {
      const int topD = cands[size_t(top)].d;
      const bool beatsAll =
          outranksPruned(topD) &&
          std::all_of(wholeRepeating.begin(), wholeRepeating.end(), [&](int r) { return outranks(topD, r); });
      if (beatsAll && !cachedRepeats(topD, true)) return top;
      if (wholeAmbiguous) *wholeAmbiguous = true;
      return -1;
    }
    if (wholeAmbiguous && (tied > 1 || sawRepeating)) *wholeAmbiguous = true;
    return -1;
  };
  const auto matches = [&](int y, int refY, int rows, bool colours, bool includeMargins = false) {
    // Margins may veto a boxed match, never break a repeat tie.
    const bool fullWidth = includeMargins && colours;
    const int lo = fullWidth ? 0 : cellLo_, hi = fullWidth ? cells_ : cellHi_;
    for (int i = 0; i < rows; ++i) {
      const size_t a = size_t((y + i) / opts_.blockRows) * cells_;
      const size_t b = size_t((refY + i) / opts_.blockRows) * cells_;
      for (int c = lo; c < hi; ++c) {
        if (excl_[a + c] || exclRef_[b + c]) continue;
        if (cur.cellRow(y + i)[c] != ref.cellRow(refY + i)[c]) return false;
        if (colours && cur.sampleRow(y + i)[c] != ref.sampleRow(refY + i)[c]) return false;
      }
    }
    return true;
  };
  // Longer moves can tie on a few moving columns (#2638), or one can
  // win outright (#2644) while the exact move lost the area vote.
  // Only displace a tie or a weak winner if every competing move fails
  // the whole overlap and the shorter step
  // matches even plain cells in the voting columns, without any tolerance.
  const auto resolvesWeakMatches = [&](int d, bool includeMargins = false) {
    // A page drawn late shows only part of what the wheel has asked for.
    // Behind the timing such a step looked boxed and was taken as still:
    // the frame became the reference one step from where it was placed,
    // and every later row was off by it (#3036).
    // Ahead of the timing the rows were lost the same way: with 100 ms or more
    // between two frames the wheel step was called over while the page still
    // moved (#3071). Accepted only if the page moved in the very last frame,
    // and by no more than one wheel step of auto-scroll.
    const bool movesOn = velocity_ > 0 && framesSincePlaced_ == 1 && expected >= 0;
    const bool offTiming =
        includeMargins && (d < expected || (movesOn && d - expected <= kWheelStepShare * height_));
    if (d <= 0 || !(fitsStep(d) || offTiming)) return false;
    for (const Candidate& other : cands) {
      if (other.d == d) continue;
      double rowsDiffer = 0.0;
      if (wholeCells(cur, ref, other.d, &rowsDiffer) >= kWholeShare) return false;
      // Rows that look alike let wrong shorter steps be accepted too (#3071).
      // Those differ in nearly every row; the page with something changing in
      // place differs in a few. A second guard only: no test or recording needs
      // it. Where the shorter step is the right one, a longer one that matches
      // everything repeats the page, and the check for repeats below refuses it.
      if (other.accepted && other.d <= d && !(includeMargins && rowsDiffer >= kLookAlikeRows)) return false;
    }
    if (!matches(0, d, height_ - d, true, includeMargins)) return false;
    // Check for repeats even at shifts the coarse search didn't retain.
    // Any other exact overlap starts with one frame's first rows in the other.
    const int rows = std::min(16, height_ - d);
    for (int y = 0; y <= height_ - rows; ++y) {
      if (y != d && matches(0, y, rows, false)) return false;
      if (matches(y, 0, rows, false)) return false;
    }
    return true;
  };
  bool wholeMove = mark != 0;
  if (!wholeMove && (why != SkipReason::Ambiguous || hinted || repeatRejected)) {
    bool wholeAmbiguous = false;
    const int rescueOver = (stillish && pick >= 0 && cands[size_t(pick)].cells < share + kStillMargin) ? -1 : pick;
    const int whole = wholeRescue(rescueOver, &wholeAmbiguous);
    const bool disputed = hinted && (pick >= 0 || why == SkipReason::Ambiguous);
    if (whole >= 0 && (!disputed || resolvesWeakMatches(cands[size_t(whole)].d))) {
      pick = whole;
      byExp = false;
      why = SkipReason::None;
      wholeMove = true;
    } else if (wholeAmbiguous) {
      pick = -1;
      byExp = false;
      why = SkipReason::Ambiguous;
      repeatRejected = true;
      repeatFloor = std::max(repeatFloor, kWholeCells);
    }
  }
  if (stillish && !wholeMove && (!repeatRejected || repeatFloor < share + kStillMargin) &&
      (pick < 0 || cands[size_t(pick)].cells < share + kStillMargin)) {
    // Not still where a move agrees in every cell and band and standing
    // still disagrees in most rows of tiles: a page of rows alike
    // but for their numbers, moved by six of them while the hint said 0,
    // stood still to 0.984 of its cells, and the move of 240 agreed in all
    // but moved too few tiles to be accepted. Taken as still, the frame
    // became the reference 240 rows from where it was placed (#2708). The
    // frame is refused instead; the next is matched against the last proved
    // one. A still frame that disagrees in one place (a caret blinking off on
    // a page of identical lines) stays still.
    if (share < 1.0 && std::any_of(cands.begin(), cands.end(), [](const Candidate& c) {
          return c.d != 0 && c.cells >= 1.0 && c.bands >= 1.0;
        }) && changedInMostRows())
      return skip(SkipReason::Ambiguous);
    return noMovement(true);
  }
  const auto spansPage = [&](const Candidate& c) {
    const int bands = int(bandLo_.size()) - 1;
    int first = bands, last = -1;
    for (size_t i = 0; i < c.moving.size(); ++i) {
      if (c.moving[i] != 1) continue;
      const int column = int(i % size_t(bands));
      first = std::min(first, column);
      last = std::max(last, column);
    }
    return 4 * (last - first) >= 3 * bands;
  };
  // Among rows that look alike the search may not list the exact step, only one
  // a row beside it, or a wrong one wins on the few tiles that moved with it.
  // Either way the frame was taken as still although the page moved just as far
  // as the wheel asked (#3063). The frame's first rows find the exact step in
  // the reference. It needs the proof of a boxed match: side margins included,
  // and three quarters of the width. Only where most of the frame looks still:
  // elsewhere a weak pick is refused, not taken for a page at rest.
  if (hinted && !wholeMove && share >= opts_.stillFallback && share < kWholeCells &&
      (pick < 0 || wholeCells(cur, ref, cands[size_t(pick)].d) < kWholeShare)) {
    int step = 1;
    while (2 * step <= height_ && !matches(0, step, std::min(16, height_ - step), false)) ++step;
    if (2 * step <= height_ && fitsStep(step) && resolvesWeakMatches(step, true)) {
      size_t exact = 0;
      while (exact < cands.size() && cands[exact].d != step) ++exact;
      const bool listed = exact < cands.size();
      if (!listed) {
        Tally bands, cells;
        bandTally(cur, ref, step, bands);
        cellTally(cur, ref, step, cells);
        Candidate c;
        c.d = step;
        judge(c, bands, cells, 0, height_ - step);
        cands.push_back(std::move(c));
      }
      if (cands[exact].rows >= opts_.minEvidenceRows && spansPage(cands[exact])) {
        pick = int(exact);
        byExp = false;
        why = SkipReason::None;
      } else if (!listed) {
        // Not left in the list: the checks below take an accepted step from it.
        cands.pop_back();
      }
    }
  }
  // High-confidence narrow-overlap fallback for unhinted fast single-frame snap
  // steps leaving [minOverlapRows, max(sliverRows, 128)] rows of overlap (#2510).
  // Runs after wholeRescue so a small repeating overlap cannot overwrite a
  // larger whole-overlap match found by searchPair (#2703).
  if (!hinted && pick < 0 && noMatch && why != SkipReason::Ambiguous && !still &&
      std::min(height_ / 2, std::max(sliverRows(opts_, height_), 128)) > opts_.minOverlapRows) {
    double narrowRepeatFloor = 0.0;
    std::vector<Candidate> narrow = searchNarrowOverlap(cur, ref, expected, false, &narrowRepeatFloor);
    bool nb = false;
    SkipReason nw = SkipReason::None;
    const int np = decide(narrow, expected, uncertainty, hinted, &nb, &nw, nullptr, dropPhantom);
    if (np >= 0 && narrowRepeatFloor > 0.0 && narrow[size_t(np)].cells < narrowRepeatFloor - opts_.tieCells) {
      why = SkipReason::Ambiguous;
      repeatRejected = true;
      repeatFloor = std::max(repeatFloor, narrowRepeatFloor);
    } else if (np >= 0) {
      peerPool.clear();
      jointRepeatCache.clear();
      cands = std::move(narrow);
      pick = np;
      byExp = nb;
      why = SkipReason::None;
    } else if (narrowRepeatFloor > 0.0) {
      why = SkipReason::Ambiguous;
      repeatRejected = true;
      repeatFloor = std::max(repeatFloor, narrowRepeatFloor);
    }
  }
  bool redrawPick = false;
  // Browsers can redraw text or images during a wheel step. Only
  // reconsider an uncontested forward step while following. Never search
  // with a wider tolerance or change the check against the saved image.
  if (pick < 0 && why == SkipReason::NoMatch && !hinted && !still && share < opts_.stillFallback &&
      state_ == TrackState::Following && !skipsSincePlaced_ && lastMove_ > 0 && !viewMoved_) {
    bool contested = false;
    for (size_t i = 0; i < cands.size(); ++i) {
      const Candidate& c = cands[i];
      if (!verifiedRedraw(frame, cur, ref, c)) continue;
      if (std::any_of(cands.begin(), cands.end(), [&](const Candidate& other) {
            return other.d != c.d && (other.accepted || other.cells >= c.cells - opts_.recoverTie);
          })) {
        contested = true;
        break;
      }
      pick = int(i);
      break;
    }
    if (pick < 0 && !contested && std::none_of(cands.begin(), cands.end(), [&](const Candidate& c) {
          return c.accepted || c.cells >= opts_.acceptCellsStrong;
        })) {
      const int step = diagramStep(cur, ref);
      if (step) {
        Tally bands, cells;
        bandTally(cur, ref, step, bands);
        cellTally(cur, ref, step, cells);
        Candidate c;
        c.d = step;
        judge(c, bands, cells, 0, height_ - step);
        if (c.rows >= opts_.minEvidenceRows && !repeatingMatch(cur, c) &&
            !contradicted(cur, lastPos_ + step, opts_.keepShare)) {
          pick = int(cands.size());
          cands.push_back(std::move(c));
        }
      }
    }
    if (pick >= 0) {
      redrawPick = true;
      byExp = false;
      why = SkipReason::None;
    }
  }
  // Without a wheel hint while following, a direction reversal that jumps over
  // half a screen or extends the image cannot trust a pair match that has a
  // same-column rival or a look-alike elsewhere in the saved image (#2699).
  const auto reverseJump = [&](int step) {
    return !hinted && skipRun_ == 0 && lastMove_ != 0 && step != 0 && (step > 0) != (lastMove_ > 0) &&
           (2 * std::abs(step) > height_ || lastPos_ + step < top_ || lastPos_ + step + height_ > bottom_);
  };
  // A page that repeats (a pull request's tables, one every 1,010 rows) fits
  // the pair at its place and a period away. Turning back more than half a
  // screen from one frame to the next, against the way the page was going,
  // is the look-alike when the pair also fits, nearly as well, at a place
  // that goes on the way the page went: GitHub's page, moved on 414 rows
  // after a pause, was placed 596 rows back at 0.987 of its cells against
  // 0.967 for the right place, and every later frame was a table short
  // (#1797). Not on the driver's hint, which says where the page is.
  if (pick >= 0 && !hinted && skipRun_ == 0 && lastMove_ != 0) {
    const Candidate& p = cands[size_t(pick)];
    // A turn back that the whole overlap agrees with is the page's: a person
    // flicking back hard after a pause.
    if ((p.d > 0) != (lastMove_ > 0) && 2 * std::abs(p.d) > height_ && !wholeAgrees(p.d)) {
      int ahead = -1;
      for (size_t i = 0; i < cands.size(); ++i) {
        const Candidate& c = cands[i];
        if (!c.accepted || c.d == 0 || (c.d > 0) != (lastMove_ > 0) || c.cells < opts_.recoverCells ||
            c.bandsKept < opts_.acceptBands || c.cells < p.cells - opts_.recoverTie)
          continue;
        // The page, not a part at a pace of its own: it moves at least as
        // much of the frame as the turn back does, in mostly the same columns.
        if (c.movingTiles < p.movingTiles || !sameColumns(p, c) || cachedRepeats(c.d)) continue;
        if (ahead < 0 || c.cells > cands[size_t(ahead)].cells) ahead = int(i);
      }
      if (ahead >= 0) pick = ahead;
    }
  }

  // Nothing to compare only when there is nothing: a frame and a reference
  // that both show enough are no blank stretch, whatever the search found
  // (a jump past what the last frame showed is no match, and is looked up).
  if (why == SkipReason::NoEvidence && texturedRows_.back() >= 4 * opts_.minEvidenceRows &&
      texturedRowCount(ref) >= 4 * opts_.minEvidenceRows)
    why = SkipReason::NoMatch;
  long long pos = 0;
  int d = 0;
  bool recovered = false;
  std::vector<Candidate> pairCands;  // the pair's own, where the image gave the place
  // Most of the frame stood still and what moved does not span it: an inner
  // scroll area under the pointer (a page's code block), not the page.
  // (Not a movement the whole overlap agrees with: that is no box. A box's
  // page stood still around it, and disagrees where the box's move puts it;
  // a table of near-equal rows moved by two of them agrees.)
  if (pick >= 0 && !wholeMove && share >= opts_.stillFallback && boxed(cands[size_t(pick)]) && !wholeAgrees(cands[size_t(pick)].d) &&
      cands[size_t(pick)].coverage < (share >= opts_.stillMostly ? opts_.stillCoverageMostly : opts_.stillCoverage)) {
    // A repeating page can look boxed even when the changing columns
    // span the frame (#2649). Require motion across three quarters of
    // the voting bands: a narrower pane between blank or repeating
    // margins can also match exactly. A fixed margin detail vetoes it.
    const Candidate& c = cands[size_t(pick)];
    if (!hinted || c.d <= 0 || 2 * c.d > height_ || c.cells != 1.0 || c.bands != 1.0 ||
        !spansPage(c) || !resolvesWeakMatches(c.d, true))
      return noMovement(true);
  }
  // The image's say on a place. Lenient while following (what changes in
  // place is taken as first seen); after skipped frames the frame must show
  // what the image holds there (recoverKeepShare): the page may be anywhere
  // by then, and content that only looks like the image's (paragraphs past
  // a blank stretch that differ from those above it in their numbers) was
  // "found again" among them (#1515's acceptance, Cinnamon and Hyprland).
  // And the cells of its own layer must agree nearly all (recoverCells,
  // within the tiles that move with it: another layer of the page, a side bar
  // at its own pace, disagrees anyway): bands cannot tell such look-alikes
  // apart, their few differing cells can.
  // And a third of its rows at least must lie inside the image: an overlap
  // of a few rows at the image's edge agrees all too easily. The same for a
  // place the image lookup finds: the frame is not where the last one says,
  // so it is found again wherever it is.
  // None of this where the driver's hint says where the page is (auto-scroll
  // knows its steps): the hint chooses among look-alikes, as before (the
  // ruler page's equal rows after one skipped frame of a step).
  const auto hintSays = [&](int at) { return hinted && std::abs(at - expected) <= uncertainty; };
  const auto refused = [&](const Candidate& c, bool found) {
    const bool strict = (found || (skipRun_ > 0 && !dynWarmupRecovery)) && !hintSays(c.d);
    const long long at = lastPos_ + c.d, inside = std::min(bottom_, at + height_) - std::max(top_, at);
    // The latest placed frame's new rows are still pending and not written to
    // the store yet, so a store lookup only compared rows in [extentLo0_,
    // extentHi0_). When fewer than a third of a screen was actually written
    // there, check the full overlap against the reference frame too (#3006).
    const long long writtenInside = std::min(extentHi0_, at + height_) - std::max(extentLo0_, at);
    const bool pendingWeak = found && strict && (skipRun_ > 0 || std::abs(c.d - lastMove_) > 2) &&
                             3 * writtenInside < height_ &&
                             (std::abs(c.d) >= height_ || wholeCells(cur, ref, c.d) < opts_.recoverCells);
    // A place the image lookup finds is judged against the image as a whole
    // (it holds the page's layers as placed), the pair's against its own layer.
    // A frame placed where the image holds every row of it shows content the
    // image has: it must agree as a place found again does (a look-alike 579
    // rows back, at 0.88 of its cells, while the page went down, left a
    // GitHub pull request 952 rows short on Cinnamon).
    const bool known = at >= top_ && at + height_ <= bottom_;
    // A place off the driver's hint that overlaps less than half the frame
    // must agree as one found again does. Such a place has only its own
    // agreement over a small overlap as proof, and a look-alike's is partial:
    // on the ruler page a frame of the first step that came late, at 95 where
    // the hint said 13, was placed 452 rows up at 0.75 of its cells (1.00 at
    // 95), and the image kept 425 rows of it on top in 11 of 30 starved runs
    // (#1999). Nearer places keep the lenient check: a sticky header that
    // appears while the page moves shares tiles with it and keeps a true move
    // under recoverCells (Sol on #2002), and on a starved X server the frames
    // come late, so the page is often some way past the hint. Pair matches use
    // c.cells (whole overlap) here too, so a repeating look-alike that drops
    // disagreeing columns out of c.cellsKept cannot slip past the hint (#2721).
    const bool offHint = hinted && !hintSays(c.d) && 2 * std::abs(c.d) > height_;
    return pendingWeak ||
           (strict && ((found ? c.cells : c.cellsKept) < opts_.recoverCells || 3 * inside < height_)) ||
           (known && !hintSays(c.d) && c.cells < opts_.recoverCells) ||
           (offHint && c.cells < opts_.recoverCells) ||
           contradicted(cur, at, strict ? std::max(opts_.keepShare, opts_.recoverKeepShare * c.area) : opts_.keepShare);
  };
  // A tie the expected offset broke is checked against the whole overlap:
  // where the pick does not agree over it and exactly one tied place does
  // over a larger overlap, a shorter move the same way, that place is the
  // page's. At the page's end the page moves less than auto-scroll's step: on
  // the ruler page the true +2 and a look-alike at +28 both agreed in every
  // cell of their own moving tiles, the hint (53) chose +28, which agrees in
  // 0.47 of the whole overlap against 1.00 for +2, and the image got 26 rows
  // too many (#1999). Only a larger overlap: a share is easily whole over a
  // few rows, and on a repeating page with a panel over the true overlap a
  // longer move by the period agreed whole and took 256 rows too many (Sol
  // on #2002).
  if (pick >= 0 && byExp && !wholeMove && wholeCells(cur, ref, cands[size_t(pick)].d) < kWholeShare) {
    const int pd = cands[size_t(pick)].d;
    int other = -1, count = 0;
    for (size_t i = 0; i < cands.size(); ++i) {
      const Candidate& c = cands[i];
      if (int(i) == pick || !c.accepted || c.cells < cands[size_t(pick)].cells - opts_.tieCells) continue;
      if (c.d == 0 || (c.d > 0) != (pd > 0) || std::abs(c.d) >= std::abs(pd)) continue;
      if (wholeCells(cur, ref, c.d) >= kWholeShare) {
        other = int(i);
        ++count;
      }
    }
    if (count == 1) {
      pick = other;
      byExp = false;
    }
  }
  // A narrow repeating pane can win even at the wrong offset (#2652).
  // Look for an isolated fixed mark in otherwise plain margins on both
  // sides, including the part of a margin inside the voting area. A
  // scrollbar, header or detailed side pane must be free to pin normally.
  const auto fixedMargin = [&](int step) {
    int marked = 0;
    const auto margin = [&](int c, int direction) {
      bool plain = false, previousMark = false;
      for (; c >= 0 && c < cells_; c += direction) {
        int background = -1, balance = 0, detail = 0;
        bool conflict = false;
        for (int y = 0; y < height_; ++y) {
          const size_t i = size_t(y / opts_.blockRows) * cells_ + c;
          if (excl_[i] || exclRef_[i] || closed_[i]) continue;
          const auto sameCell = [&](int row) {
            return cur.cellRow(y)[c] == ref.cellRow(row)[c] && cur.sampleRow(y)[c] == ref.sampleRow(row)[c];
          };
          if (!sameCell(y)) return plain;
          // Cancel unlike rows in pairs. A mark in the first row
          // must not become the background for the whole column.
          if (!balance) background = y;
          if (sameCell(background)) {
            ++balance;
          } else {
            --balance;
            // A sparse tip beside a tall stationary body belongs
            // to that control, not to an isolated mark.
            if (++detail > opts_.blockRows) return plain && !previousMark;
          }
          const int other = y + step;
          if (other < 0 || other >= height_) continue;
          const size_t j = size_t(other / opts_.blockRows) * cells_ + c;
          if (!exclRef_[j] && !closed_[j] && !sameCell(other)) conflict = true;
        }
        if (background < 0) break;
        plain |= detail == 0;
        // A mark one cell wide can straddle a cell boundary.
        if (conflict && ++marked > 2) return false;
        previousMark = conflict;
      }
      return plain;
    };
    return margin(0, 1) && margin(cells_ - 1, -1) && marked != 0;
  };
  if (pick >= 0 && share >= opts_.stillMostly && boxed(cands[size_t(pick)])) {
    const Candidate& c = cands[size_t(pick)];
    if (fixedMargin(c.d)) return noMovement(false);
    // A weak winner can lose even between blank margins. Check for
    // an exact overlap near it, including offsets the coarse search
    // missed. This can veto a placement, never choose one.
    if (c.bands < kWholeShare && wholeCells(cur, ref, c.d) < share) {
      // A fixed panel disagrees at every offset, and a narrow strip
      // can repaint independently (#2657). Compare columns that actually
      // changed in place. A nearby move must explain nearly all of them
      // exactly and more than the proposed move. Never place it on that
      // evidence alone.
      const auto same = [&](int x, int y, int other) {
        return cur.cellRow(y)[x] == ref.cellRow(other)[x] && cur.sampleRow(y)[x] == ref.sampleRow(other)[x];
      };
      const auto visible = [&](int x, int y, const auto& excluded) {
        const size_t i = size_t(y / opts_.blockRows) * cells_ + x;
        return !excluded[i] && !closed_[i];
      };
      std::vector<int> changed;
      for (int x = cellLo_; x < cellHi_; ++x)
        for (int y = 0; y < height_; ++y)
          if (visible(x, y, excl_) && visible(x, y, exclRef_) && !same(x, y, y)) {
            changed.push_back(x);
            break;
          }
      const auto support = [&](int d) {
        return std::count_if(changed.begin(), changed.end(), [&](int x) {
          bool moved = false;
          for (int y = std::max(0, -d); y < std::min(height_, height_ - d); ++y) {
            if (!visible(x, y, excl_) || !visible(x, y + d, exclRef_)) continue;
            if (!same(x, y, y + d)) return false;
            if (visible(x, y, exclRef_) && !same(x, y, y)) moved = true;
          }
          return moved;
        });
      };
      const auto picked = support(c.d);
      const int limit = height_ - sliverRows(opts_, height_);
      for (int d = std::max(-limit, c.d - kWalk); d <= std::min(limit, c.d + kWalk); ++d) {
        if (d == 0 || d == c.d) continue;
        if (matches(std::max(0, -d), std::max(0, d), height_ - std::abs(d), true)) return noMovement(false);
        const auto other = support(d);
        if (other > picked && double(other) >= kWholeShare * double(changed.size())) return noMovement(false);
      }
    }
  }
  // The pair's place, also when the image's check refuses it: the image
  // lookup that finds the same place again confirms it, as before.
  int pairD = INT_MIN;
  bool reverseRefused = false;
  if (pick >= 0) {
    d = cands[size_t(pick)].d;
    pos = lastPos_ + d;
    // The same while put.gd's own wheel notches down are still to land: a
    // pick back up, outside the hint, that jumps over half a screen or
    // extends the image goes against what was sent (#2708: the repeat page at
    // 100%, three notches sent, hint +357, placed 854 rows back at 0.99, a
    // row number's tens digit apart). Not the timing hint's sign alone: an
    // eased page runs ahead of it, so what is still owed can point back.
    const bool againstNotches = hint.sentNotches > 0 && d < 0 && !hintSays(d) &&
                                (2 * -d > height_ || lastPos_ + d < top_);
    if (reverseJump(d) || againstNotches) {
      const Candidate& p = cands[size_t(pick)];
      bool rival = false;
      std::vector<long long> otherLayers;
      for (const Candidate& c : cands) {
        if (!c.accepted || std::abs(c.d - d) < kSamePlaceRows) continue;
        if (sameColumns(c, p)) {
          if (c.cells >= p.cells - opts_.tieCells) rival = true;
        } else {
          otherLayers.push_back(lastPos_ + c.d);
        }
      }
      if (rival || lookAlike(cur, pos, otherLayers)) {
        pick = -1;
        why = SkipReason::Ambiguous;
        reverseRefused = true;
      }
    }
  }
  // When the hint has moved beyond half a frame, a weak off-hint stripe alias
  // is not enough to place or re-anchor after skipped frames. It needs the
  // edge and cell confirmation that permits a genuine source run-ahead; a
  // near-hint final-lines placement and a whole-frame match are unaffected.
  // Refused before the image check, it marks nothing dynamic, anchors
  // nothing and leaves the saved-image search to its strict checks
  // (#2708, consolidated #2720).
  const bool insufficientHintOverlap = hinted && 2 * std::abs(expected) > height_;
  const auto refuseWeakFarAlias = [&] {
    if (pick < 0 || r.onHint || (wholeMove && !recovered) || !insufficientHintOverlap ||
        hintSays(cands[size_t(pick)].d))
      return;
    const Candidate& candidate = cands[size_t(pick)];
    if (candidate.edgeKept >= 0.75 && candidate.cellsKept >= opts_.recoverCells &&
        candidate.coverage >= opts_.minRowCoverage)
      return;
    cands[size_t(pick)].accepted = false;
    pick = -1;
    pairD = INT_MIN;
    if (refusedUnexplained) hasRefusedCand = false;  // nor an earlier unexplained candidate's place
    why = SkipReason::NoMatch;
  };
  refuseWeakFarAlias();
  // A hinted pair pick outside the driver's hint whose step exceeds half the
  // frame (less than half the frame overlaps) and whose entire overlap repeats
  // verbatim inside the frame cannot place it (#3447): neither the pixels nor
  // the hint point there (e.g. an icon-only sliver three rows up winning over a
  // 1 px icon/text split at the hinted step).
  if (pick >= 0 && hinted && !hintSays(cands[size_t(pick)].d) && 2 * std::abs(cands[size_t(pick)].d) > height_ &&
      cachedRepeats(cands[size_t(pick)].d)) {
    cands[size_t(pick)].accepted = false;
    pick = -1;
    pairD = INT_MIN;
    why = SkipReason::Ambiguous;
  }
  // After a jump past all that the last frame showed, every place the pair
  // offers is a look-alike. On a page of rows with one layout the best of them
  // was joined at 0.80 of its cells, and the image went on from there without
  // the rows between (#2829). What moved with such a pick (the background, the
  // words the rows share) comes back elsewhere in both frames about as well as
  // it matches: with a second accepted place, nothing says which one is right.
  // Without one, the search has ruled the repeats out. Judged on the tiles that
  // moved with the pick: on real pages a header or side bar not yet learned
  // lowers how well the whole frame agrees, and plain parts repeat. The image
  // lookup may still find the frame's one place, however far back.
  // In a folder of numbered files the look-alikes agree in 0.95 to 0.98 of the
  // cells, and one was joined thousands of rows short (#3473). There too
  // something doesn't fit in most rows: each row's number. A second place that
  // was ruled out since then for repeating counts as well: so does the first.
  // A hand-scrolled step on a repeating list must rest on agreeing distinctive
  // cells rather than repeating row boilerplate alone (#3510).
  if (pick >= 0 && !hinted && !mark && !expMayStand() && lacksDistinctiveRows(cur, ref, cands[size_t(pick)])) {
    pick = -1;
    why = SkipReason::Ambiguous;
    lookAlikeRefused = true;
    if (refusedUnexplained) hasRefusedCand = false;
  }
  const bool numbersDiffer = pick >= 0 && disagreesInMostRows(cands[size_t(pick)].rowVerdicts);
  if (pick >= 0 && !hinted && (cands[size_t(pick)].cells < opts_.recoverCells || numbersDiffer)) {
    const Candidate& p = cands[size_t(pick)];
    const int y0 = std::max(0, -p.d), y1 = std::min(height_, height_ - p.d);
    const auto second = [&](const std::vector<Candidate>& places) {
      return std::any_of(places.begin(), places.end(), [&](const Candidate& c) { return c.accepted && c.d != p.d; });
    };
    const double repeats = p.bandsKept - kLookAlikeMargin;
    if ((second(cands) || (numbersDiffer && second(peerPool))) && selfRepeat(cur, y0, y1, pos, &p) >= repeats &&
        selfRepeat(ref, y0 + p.d, y1 + p.d, lastPos_, &p, p.d) >= repeats) {
      pick = -1;
      why = SkipReason::Ambiguous;
      lookAlikeRefused = true;
      if (refusedUnexplained) hasRefusedCand = false;
    }
  }
  if (pick >= 0) {
    // A redraw does not have the normal pair agreement. If the image
    // refuses it, a lookup even at this same offset must pass the full
    // saved-image and look-alike checks.
    if (!redrawPick) pairD = d;
    if (refused(cands[size_t(pick)], false)) {
      bool retried = false;
      bool repeatVetoed = false;
      const bool usePrev = prevHasPos_ && prevSig();
      const Signature* other = usePrev ? prevSig() : &ref;
      const long long otherPos = usePrev ? prevPos_ : lastPos_;
      const bool otherViewMoved = usePrev ? prevViewMoved_ : viewMoved_;
      if (!otherViewMoved && state_ != TrackState::Lost &&
          observeOnce(cur, *other, pos, otherPos, &cands, pick, true)) {
        clearRepeatCache();
        refreshRefIncl(lastPos_);
        leaveOutFront(cur, ref);
        Tally tb, tc;
        bandTally(cur, ref, d, tb);
        cellTally(cur, ref, d, tc);
        Candidate refreshed;
        refreshed.d = d;
        judge(refreshed, tb, tc, std::max(0, -d), std::min(height_, height_ - d));
        if (refreshed.accepted && !refused(refreshed, false)) {
          if (!hinted && !mark && !expMayStand() && cachedRepeats(d, true)) {
            repeatVetoed = true;
            repeatRejected = true;
            repeatFloor = std::max(repeatFloor, refreshed.cells);
          } else {
            cands[size_t(pick)] = std::move(refreshed);
            retried = true;
          }
        }
      }
      if (!retried) {
        if (!repeatVetoed) {
          refusedCandPos = pos;
          hasRefusedCand = true;
          refusedKnown = false;
          refusedUnexplained = false;
        }
        pick = -1;
        why = repeatVetoed ? SkipReason::Ambiguous : SkipReason::Contradicted;
        // A far or opposite-sign place off the hint that the check refused is
        // no pair's place the image lookup may confirm leniently: found there
        // again, it must pass the check of a place found again (Sol on #2002,
        // #2734).
        if (repeatVetoed ||
            (hinted && !hintSays(d) &&
             (2 * std::abs(d) > height_ || (d != 0 && expected != 0 && (d > 0) != (expected > 0)))))
          pairD = INT_MIN;
      }
    }
  }
  // Found again by the pair, against the last frame placed before the
  // skipped ones: the page may have gone anywhere since, and the pair sees
  // only offsets near that frame. The place must be the only one in the image
  // that fits (look-alike paragraphs below a blank stretch matched one
  // paragraph above it in the pair's window, and several others in the image).
  // The pair's own other offsets are look-alikes too, and the only ones to
  // be seen while the image holds nothing written yet (the first frames'
  // cells wait until the mask has learned a few steps).
  // Of the same layer: moving mostly the same tiles (another layer, a side
  // bar at its own pace, is no look-alike of the page).
  const auto sameLayer = [](const Candidate& a, const Candidate& b) {
    int both = 0;
    for (size_t t = 0; t < a.moving.size() && t < b.moving.size(); ++t) both += a.moving[t] == 1 && b.moving[t] == 1;
    return 2 * both >= std::min(a.movingTiles, b.movingTiles);
  };
  const auto pairLookAlike = [&] {
    const Candidate& p = cands[size_t(pick)];
    for (const Candidate& c : cands)
      if (c.accepted && std::abs(c.d - d) >= kSamePlaceRows && c.cells >= p.cells - opts_.recoverTie && sameLayer(c, p)) return true;
    return false;
  };
  // The pair's other accepted places: where the image fits the frame better
  // at one of them, that is another layer of the frame moving at its own
  // pace (a side bar on MDN fills much of it), not a look-alike.
  std::vector<long long> pairPlaces;
  for (const Candidate& c : cands)
    if (c.accepted) pairPlaces.push_back(lastPos_ + c.d);
  // And without the driver's hint, after skipped frames the page may have
  // moved by anything, also past the reference: where the frame or its
  // reference repeats itself (a pull request's tables of equal rows, 505
  // rows apart) about as well as the pair matches, the offset is known only
  // modulo that period, and the pair finds the look-alike one or two
  // periods short of a jump past the reference (#1515's re-check on
  // Cinnamon: 1,010 rows missing after a place "found again" at 0.80).
  // Still lost: scrolled back, the image lookup finds the place.
  // Compared on the rows the pair compared: the frame's [max(0, -d),
  // min(H, H - d)), the reference's those plus d.
  if (pick >= 0 && skipsSincePlaced_ > 0 && !hinted) {
    const int dd = cands[size_t(pick)].d, y0 = std::max(0, -dd), y1 = std::min(height_, height_ - dd);
    if (std::max(selfRepeat(cur, y0, y1, pos), selfRepeat(ref, y0 + dd, y1 + dd, lastPos_)) >= cands[size_t(pick)].bands - kRepeatMargin) {
      pick = -1;
      why = SkipReason::Ambiguous;
      pairD = INT_MIN;  // the image lookup does not confirm it either: there it is a place found again
    }
  }
  if (pick >= 0 && skipRun_ > 0 && !hintSays(d) && (pairLookAlike() || lookAlike(cur, pos, pairPlaces))) {
    pick = -1;
    why = SkipReason::Ambiguous;
  }
  // Nothing moved as the page, and most of the frame stood still: the page
  // did not move, and something changed in place (a video, an inner scroll
  // area, an animation). Not a lookup: a reader who jumped leaves nothing
  // where it was. So also when the frame stood still by stillFrame's rule
  // for a frame with next to nothing textured (a blank page end under a
  // header and a footer, one small cell changing: a spinner, a caret), where
  // the share of textured cells says nothing: such a frame is never placed
  // on the hint, so a page that rests there can end.
  // At rest over a large playing video (>50% of textured cells): share fell
  // below stillFallback, but consecutive frames show the rest of the frame
  // standing strictly still against both ref and prev while the video keeps
  // changing (#1537). Require share >= minArea against ref first so a foreign
  // page with a playing video never marks the real page's rows dynamic.
  const double restMinShare = frameSerial_ >= 2 ? std::min(opts_.minArea, 0.08) : opts_.minArea;
  if (pick < 0 && why != SkipReason::Ambiguous && !still && state_ != TrackState::Lost &&
      share < opts_.stillFallback && share >= restMinShare) {
    if (prevHasPos_ && prevPos_ == lastPos_ && prevSig() &&
        observeOnce(cur, *prevSig(), lastPos_, lastPos_, nullptr, -1, true)) {
      clearRepeatCache();
      still = stillFrame(cur, ref, lastPos_, &share);
      if (still) return noMovement(true);
    }
    if (!hasRefusedCand && !insufficientHintOverlap) {
      refusedCandPos = lastPos_;
      hasRefusedCand = true;
      refusedKnown = true;
    }
  }
  if (!lostManual && pick < 0 && why != SkipReason::Ambiguous && (share >= opts_.stillFallback || still)) return noMovement(false);
  if (pick < 0 && why != SkipReason::NoEvidence) {
    // Not where the last frame says: look in the image (the user scrolled
    // back), within three screens of where it was expected; then, from the
    // second frame skipped on, in one slice of the rest of the image, the
    // next one for the next frame. The work per frame stays bounded however
    // long the image (a lost frame comes every frame while a person looks
    // for the place), and the whole image is looked through within a few.
    const long long expPos = lastPos_ + expected;
    std::vector<Candidate> found = searchStore(cur, expPos, expPos - 3LL * height_, expPos + 3LL * height_, 4);
    bool fb = false;
    SkipReason fw = SkipReason::None;
    int storeUnexp = -1;
    int fp = decide(found, expected, uncertainty, hinted, &fb, &fw, &storeUnexp, dropPhantom);
    if (fp < 0 && fw != SkipReason::Ambiguous && skipRun_ >= 1) {
      const long long lo = top_ - height_, hi = bottom_;
      if (sweep_ < lo || sweep_ > hi) sweep_ = lo;
      found = searchStore(cur, expPos, sweep_, sweep_ + kSweepRows - 1, 2);
      sweep_ += kSweepRows;
      storeUnexp = -1;
      fp = decide(found, expected, uncertainty, hinted, &fb, &fw, &storeUnexp, dropPhantom);
    }
    // Nor a look-alike of it when the pair knew a place that agrees in every
    // cell (#2708: the repeat page at 100%, the page 619 rows on past the
    // image's end, tied with look-alikes 400 and 1,200 rows from it; the
    // image held only the look-alikes, and one was placed at 0.998). Before
    // anything is marked or refused from what the image found.
    if (exactTieRefused) {
      if (fp >= 0 && found[size_t(fp)].cells < 1.0) {
        fp = -1;
        fw = SkipReason::Ambiguous;
      }
      if (storeUnexp >= 0 && found[size_t(storeUnexp)].cells < 1.0) storeUnexp = -1;
    }
    // Recovering onto a playing video (>50% of card changed since stored):
    // when the image lookup found a unique match that meets the strict
    // recovery identity bar (`recoverCells` on both cells and bands, >= 1/3
    // stored overlap, non-repeating) and was rejected only by unexplained
    // tiles, either mark the changing bands dynamic immediately against a known
    // previous frame or record refusedKnown for the next frame (#2510, keeping
    // #1795's known-place guard intact).
    if (fp < 0 && storeUnexp >= 0) {
      const Candidate& uc = found[size_t(storeUnexp)];
      const long long fpos = lastPos_ + uc.d;
      const long long inside = std::min(bottom_, fpos + height_) - std::max(top_, fpos);
      if (uc.cellsKept >= opts_.recoverCells && uc.bandsKept >= opts_.recoverCells &&
          3 * inside >= height_ && !repeatingMatch(cur, uc) && !lookAlike(cur, fpos, {})) {
        if (prevHasPos_ && prevSig() && !prevViewMoved_ && (state_ != TrackState::Lost || prevPlaceKnown_) &&
            observeOnce(cur, *prevSig(), fpos, prevPos_, &found, storeUnexp, true)) {
          clearRepeatCache();
          refreshRefIncl(lastPos_);
          Tally tb, tc;
          std::vector<uint16_t> sigs;
          std::vector<uint8_t> have;
          storeCellSigs(fpos, height_, sigs, have);
          storeCellTally(cur, fpos, sigs, have, fpos, tc);
          storeBandTally(cur, fpos, 1, tb);
          Candidate refreshed;
          refreshed.d = found[size_t(storeUnexp)].d;
          judge(refreshed, tb, tc, int(std::clamp<long long>(top_ - fpos, 0, height_)),
                int(std::clamp<long long>(bottom_ - fpos, 0, height_)));
          if (refreshed.accepted && !refused(refreshed, true)) {
            found[size_t(storeUnexp)] = std::move(refreshed);
            fp = storeUnexp;
          }
        }
        if (fp < 0 && !hasRefusedCand) {
          refusedCandPos = fpos;
          hasRefusedCand = true;
          refusedKnown = true;
        }
      }
    }
    // What the image lookup finds elsewhere than the pair's place, or after
    // skipped frames, is checked as a place found again: by the strict check.
    // The pair's own place found again in the image is taken, as it was: the
    // pair agreed in every cell, and a part of the image written by a layer
    // of its own (a side bar at its own pace) made the check refuse it.
    const bool elsewhere = fp >= 0 && (pairD == INT_MIN || std::abs(found[size_t(fp)].d - pairD) >= kSamePlaceRows);
    if (reverseRefused && fp >= 0 && !hintSays(found[size_t(fp)].d) &&
        lookAlike(cur, lastPos_ + found[size_t(fp)].d, {})) {
      fp = -1;
      fw = SkipReason::Ambiguous;
    }
    if (repeatRejected && fp >= 0 && !hintSays(found[size_t(fp)].d) &&
        (std::abs(found[size_t(fp)].d) > height_ - opts_.minOverlapRows || cachedRepeats(found[size_t(fp)].d, true))) {
      fp = -1;
      fw = SkipReason::Ambiguous;
    }
    if (fp >= 0 && (elsewhere || skipRun_ > 0) && !hintSays(found[size_t(fp)].d) && refused(found[size_t(fp)], true)) {
      bool retried = false;
      bool storeRepeatVetoed = false;
      const long long fpos = lastPos_ + found[size_t(fp)].d;
      if (!lookAlikeRefused && prevHasPos_ && prevSig() && !prevViewMoved_ && state_ != TrackState::Lost &&
          observeOnce(cur, *prevSig(), fpos, prevPos_, &found, fp, true)) {
        clearRepeatCache();
        refreshRefIncl(lastPos_);
        Tally tb, tc;
        std::vector<uint16_t> sigs;
        std::vector<uint8_t> have;
        storeCellSigs(fpos, height_, sigs, have);
        storeCellTally(cur, fpos, sigs, have, fpos, tc);
        storeBandTally(cur, fpos, 1, tb);
        Candidate refreshed;
        refreshed.d = found[size_t(fp)].d;
        judge(refreshed, tb, tc, int(std::clamp<long long>(top_ - fpos, 0, height_)),
              int(std::clamp<long long>(bottom_ - fpos, 0, height_)));
        if (refreshed.accepted && !refused(refreshed, true)) {
          if (repeatRejected && !hintSays(refreshed.d) &&
              (std::abs(refreshed.d) > height_ - opts_.minOverlapRows || cachedRepeats(refreshed.d, true))) {
            storeRepeatVetoed = true;
          } else {
            found[size_t(fp)] = std::move(refreshed);
            retried = true;
          }
        }
      }
      if (!retried) {
        if (!storeRepeatVetoed && !hasRefusedCand && !lookAlikeRefused) {
          refusedCandPos = fpos;
          hasRefusedCand = true;
          refusedKnown = true;
        }
        fp = -1;
        fw = storeRepeatVetoed ? SkipReason::Ambiguous : SkipReason::Contradicted;
      }
    }
    // A place found elsewhere in the image must be the only one there that fits.
    if (fp >= 0 && (elsewhere || skipRun_ > 0) && !hintSays(found[size_t(fp)].d) && lookAlike(cur, lastPos_ + found[size_t(fp)].d, {})) {
      fp = -1;
      fw = SkipReason::Ambiguous;
    }
    if (fp >= 0) {
      pick = fp;
      d = found[size_t(fp)].d;
      pos = lastPos_ + d;
      byExp = fb;
      recovered = true;
      pairCands = std::move(cands);
      cands = found;
    } else if (why == SkipReason::None || fw == SkipReason::Ambiguous) {
      why = fw;
    }
  }
  // Nothing to compare (a blank stretch): the driver's hint bridges it, where
  // the frame placed there overlaps what the image holds (else it would leave
  // rows no frame showed, and one wild hint could take the image to its cap)
  // and what the image already has there does not say otherwise.
  if (pick < 0 && why == SkipReason::NoEvidence && hinted && lastPos_ + expected + effTop_ < bottom_ &&
      lastPos_ + expected + effBottom_ > top_ && !contradicted(cur, lastPos_ + expected, opts_.keepShare)) {
    d = expected;
    pos = lastPos_ + d;
    r.onHint = true;
    ++totals_.onHint;
    pick = 0;
  }
  // A store pick gets the same check as a pair pick (#2708, consolidated #2720).
  refuseWeakFarAlias();
  if (pick < 0) {
    if (hasRefusedCand) {
      std::swap(prev_, work_);
      prevIsLast_ = false;
      prevPos_ = refusedCandPos;
      prevHasPos_ = true;
      prevPlaceKnown_ = refusedKnown;
      prevViewMoved_ = false;
    } else {
      prevHasPos_ = false;
      prevViewMoved_ = false;
    }
    return skip(why);
  }
  // A short overlap may match a different copy of a table after a gap.
  // Unless the whole frame is back on known rows, require a second
  // independent placement and check their relative motion (#1847).
  const auto backInImage = [&] {
    // The latest extension is still pending. Require the previous
    // extent and evidence across the textured rows: flat areas can
    // remain unwritten even in an otherwise well-established frame.
    if (pos < extentLo0_ || pos + height_ > extentHi0_) return false;
    StoreFit fit;
    const double agreement = storeCells(cur, pos, 0, height_, &fit);
    return fit.rows >= opts_.minEvidenceRows && fit.rows >= opts_.recoverKeepShare * r.texturedRows &&
           agreement >= opts_.recoverCells;
  };
  if (lostManual && (!backInImage() || recoveryConflict(cur, pos))) {
    bool agrees = false;
    if (hadRecovery && pos != prevPos_ && std::abs(pos - prevPos_) < height_) {
      computeExcluded(cur, *prev_, prevPos_);
      auto pair = searchPair(cur, *prev_, 0);
      bool byExpectation = false;
      SkipReason reason = SkipReason::None;
      double prevShare = 0;
      stillFrame(cur, *prev_, prevPos_, &prevShare);
      const int i = decide(pair, 0, 0, false, &byExpectation, &reason, nullptr, prevShare < opts_.stillFallback);
      agrees = i >= 0 && !byExpectation && pair[size_t(i)].cells >= opts_.recoverCells &&
               prevPos_ + pair[size_t(i)].d == pos && !recoveryConflict(cur, pos, prev_.get(), pair[size_t(i)].d);
      computeExcluded(cur, ref, lastPos_);
    }
    if (!agrees) {
      std::swap(prev_, work_);
      prevPos_ = pos;
      prevHasPos_ = false;
      prevViewMoved_ = false;
      pendingRecovery_ = true;
      return skip(SkipReason::Ambiguous);
    }
  }
  r.confidence = r.onHint ? 0.0 : cands[size_t(pick)].cells;
  r.byExpectation = byExp;
  totals_.byExpectation += byExp;
  r.recovered = skipRun_ > 0;
  totals_.recovered += r.recovered;
  const long long prevLastPos = lastPos_;
  // Back over rows the image has: the one moment while scrolling at which a
  // wrong join shows. Before the frame is painted, and at most five times a
  // second, for the image has to be read for it.
  bool wrong = false;
  if (d != 0 && !r.onHint && pos >= extentLo0_ && pos + height_ <= extentHi0_ &&
      (atMs < 0 || comparedAt_ < 0 || atMs - comparedAt_ >= kCompareEveryMs)) {
    comparedAt_ = atMs;
    wrong = mismatches(imageFit(cur, pos, &ref, d));
  }
  // Not a step that verifiedRedraw() proved: only one place fits it.
  if (!wrong && !r.onHint && !redrawPick) wrong = doubtfulStep(cur, ref, d, r.confidence);
  totals_.mismatched += wrong;
  if (!r.onHint && !redrawPick && !hintSays(d) && !(framesSincePlaced_ == 1 && std::abs(d - expected) <= uncertainty))
    totals_.orderUnsure += orderUnsure(cur, ref, recovered ? pairCands : cands, cands[size_t(pick)]);
  followPinned(cur, ref, d);
  learn(cur, ref, d);
  returningTopRows_ = viewMoved_ ? 0 : returningTopBarRows(cur, pos);
  noteStatic(frame, d, shift_ ? &given : nullptr);
  placeFrame(frame, cur, &ref, d, pos, r);
  if (d != 0 && !viewMoved_ && !r.onHint) observeOnce(*last_, *work_, pos, prevLastPos, &cands, pick, false);
  if (!viewMoved_ && !r.onHint && hasDyn_) snapshotDynamic(frame, pos, *last_, *work_, d);
  prevIsLast_ = true;
  prevPos_ = pos;
  prevHasPos_ = true;
  prevPlaceKnown_ = true;
  prevViewMoved_ = viewMoved_;
  skipRun_ = 0;
  settledAt_ = frameAt_;
  r.state = state_ = capped_ ? TrackState::Capped : TrackState::Following;
  return r;
}

// ------------------------------------------------------------------ static columns

namespace {
// A column is static while no more than this share of its cells ever changed
// (a badge that appears, a clock: not something that comes to cover the
// column, which the frames' votes decide as before), and the page's step
// never brought anything to it.
constexpr double kStaticShare = 0.05;
// Placed pairs before any column is taken as static.
constexpr int kStaticMinPairs = 3;
// A static pane stretches where its longest run of plain rows is a real gap:
// this many rows, or a twelfth of the frame (the empty rest of a pane between
// its list and what is pinned at its foot, not the space between two entries
// or two sections of the list).
constexpr int kStaticGap = 48;
// Without such a gap, what lies under the pane's lowest plain rows still goes
// to the image's end when it is this thin (a border, the window's edge). More
// than that stays at the top with the rest: the last entries of a list that
// runs to the pane's foot are not a foot.
constexpr int kStaticTail = 8;
// A pinned part has a ground of its own where, in this many pixel rows of one
// of its 8-row blocks, the same stretch a cell wide shows no pixel of the
// pane's plain row. (A rule under a heading is a row or two; a line of text
// has no such stretch.)
constexpr int kStaticGroundRows = 3;
}  // namespace

// A fingerprint of every pixel of a cell (FNV-1a over their colours): the
// same again only when the cell shows exactly what it showed.
uint32_t ScrollTracker::printAt(const uint8_t* row, int c) const {
  const int P = opts_.cellPx;
  uint32_t h = 2166136261u;
  for (int x = c * P; x < std::min(width_, (c + 1) * P); ++x) h = (h ^ px(row + size_t(x) * 4)) * 16777619u;
  return h;
}

void ScrollTracker::staticRuns() {
  staticRuns_.clear();
  watchRuns_.clear();
  trackRuns_.clear();
  isStatic_.assign(static_cast<size_t>(cells_), 0);
  isWatched_.assign(static_cast<size_t>(cells_), 0);
  for (size_t k = 0; k < staticCols_.size();) {
    size_t e = k + 1;
    while (e < staticCols_.size() && staticCols_[e] == staticCols_[e - 1] + 1) ++e;
    const int first = staticCols_[k], past = staticCols_[e - 1] + 1;
    staticRuns_.emplace_back(first, past);
    for (int c = first; c < past; ++c) isStatic_[size_t(c)] = 1;
    k = e;
  }
  for (size_t k = 0; k < watchCols_.size();) {
    size_t e = k + 1;
    while (e < watchCols_.size() && watchCols_[e] == watchCols_[e - 1] + 1) ++e;
    const int first = watchCols_[k], past = watchCols_[e - 1] + 1;
    watchRuns_.emplace_back(first, past);
    for (int c = first; c < past; ++c) isWatched_[size_t(c)] = 1;
    // With the cell on either side; two runs a cell apart share it.
    const int from = std::max(0, first - 1), to = std::min(cells_, past + 1);
    if (!trackRuns_.empty() && trackRuns_.back().second >= from) trackRuns_.back().second = to;
    else trackRuns_.emplace_back(from, to);
    k = e;
  }
}

void ScrollTracker::noteStatic(const FrameView& f, int d, const FrameView* raw) {
  const int H = height_, C = cells_, BR = opts_.blockRows, P = opts_.cellPx, W = width_;
  std::fill(changedNow_.begin(), changedNow_.end(), 0);
  ++staticPairs_;
  // A move of the whole view (a bar opening above the page) takes every pane
  // with it: what is static then is left to the rules there were.
  if (viewMoved_ && !staticOff_) {
    staticOff_ = true;
    staticCols_.clear();
    watchCols_.clear();
    paneEdges_.clear();
    dynamicEdges_.clear();
    edgeStrips_.clear();
    staticRuns();
  }
  if (staticOff_ || staticPx_.empty()) return;
  if (d != 0 && stepsSeen_.size() < 16 && std::find(stepsSeen_.begin(), stepsSeen_.end(), std::abs(d)) == stepsSeen_.end())
    stepsSeen_.push_back(std::abs(d));
  std::fill(rowChanged_.begin(), rowChanged_.end(), 0);
  // What the pair before left untested has been seen again by now: it changed
  // again (and is judged below) or stayed while the page moved.
  if (d != 0) freshCells_.clear();
  if (!watchCols_.empty()) {
    for (int y = 0; y < H; ++y) {
    const size_t block = size_t(std::min(y / BR, blockRowCount_ - 1)) * C, at = size_t(y) * C;
    const bool there = d != 0 && y + d >= 0 && y + d < H;
    const int ys = there ? y + d : y;  // the row the page's step says this row's content came from
    const size_t srcBlock = size_t(std::min(ys / BR, blockRowCount_ - 1)) * C;
    const uint8_t* row = f.row(y);
    const uint8_t* was = &staticPx_[size_t(y) * W * 4];
    uint8_t* ever = &everChanged_[at];
    for (const auto& [first, past] : trackRuns_) {
      const int rx0 = first * P, rx1 = std::min(W, past * P);
      const bool rowSame = std::memcmp(row + size_t(rx0) * 4, was + size_t(rx0) * 4, size_t(rx1 - rx0) * 4) == 0;
      if (rowSame) continue;
      rowChanged_[size_t(y)] = 1;
      for (int c = first; c < past; ++c) {
        const size_t bi = block + size_t(c);
        // Under the excluded rectangle now or in the frame before, a change is the rectangle's.
        const bool hidden = excl_[bi] || exclWas_[bi];
        const int cx0 = c * P, cx1 = std::min(W, cx0 + P);
        bool changed = false;
        for (int x = cx0; x < cx1; ++x)
          if (px(row + size_t(x) * 4) != px(was + size_t(x) * 4)) {
            changed = true;
            if (!hidden) pxChanged_[size_t(x)] = 1;
          }
        if (!isWatched_[size_t(c)]) continue;  // the cell beside a run: only its pixel columns are watched
        if (changed) changedNow_[bi] = 1;
        if (hidden || !changed) continue;
        if (!ever[c]) {
          ever[c] = 1;
          ++colChanged_[size_t(c)];
        }
        // Arrived: it shows something the first frame did not show here, and
        // exactly what the frame before showed a step away (where the
        // rectangle did not cover it then), and the rows of the cell right
        // above and below show what lay above and below there too. Then
        // either an edge came along (one of those rows is not this row), or
        // the row is plain like them and what was here before was a flat row
        // of another colour, all of it gone. Only pixels that moved by the
        // step say so. Something that comes and goes over a pane (a browser's
        // status line fading in, a tooltip, its text changing) is for a frame
        // about as bright as what was a step away; and where its text goes,
        // the plain patch left looks like the plain patch under it, but it
        // was there between the letters before: neither is the page arriving.
        // Where the step uncovered the row, or the rectangle covered what
        // would have been its source, nothing can tell: remembered until the
        // next moving pair (drawStaticColumns).
        if (!there || exclWas_[srcBlock + size_t(c)]) {
          if (d != 0 && isStatic_[size_t(c)]) freshCells_.emplace_back(y, c);
          continue;
        }
        if (printAt(row, c) == firstPrint_[at + size_t(c)]) continue;
        // This cell's row y + dy shows what the frame before showed at ys + dy.
        const auto cameFrom = [&](int dy) {
          const uint8_t* now = f.row(y + dy);
          const uint8_t* then = &staticPx_[size_t(ys + dy) * W * 4];
          for (int x = cx0; x < cx1; ++x)
            if (px(now + size_t(x) * 4) != px(then + size_t(x) * 4)) return false;
          return true;
        };
        bool moved = cameFrom(0), edge = false;
        for (const int dy : {-1, 1}) {
          if (!moved) break;
          if (y + dy < 0 || y + dy >= H || ys + dy < 0 || ys + dy >= H) continue;
          // A row the excluded rectangle covers, now or in the frame before, says nothing either way.
          const size_t beside = size_t(std::min((y + dy) / BR, blockRowCount_ - 1)) * C + size_t(c);
          const size_t besideSrc = size_t(std::min((ys + dy) / BR, blockRowCount_ - 1)) * C + size_t(c);
          if (excl_[beside] || exclWas_[beside] || exclWas_[besideSrc]) continue;
          if (!cameFrom(dy)) {
            moved = false;
            break;
          }
          const uint8_t* other = f.row(y + dy);
          for (int x = cx0; !edge && x < cx1; ++x) edge = px(other + size_t(x) * 4) != px(row + size_t(x) * 4);
        }
        if (!moved) continue;
        // Without an edge: a flat row of another colour was here, every pixel
        // of it, and is gone (a header's band or a rule that scrolled away,
        // the page's ground a step under it in its place).
        if (!edge) {
          const uint32_t before = px(was + size_t(cx0) * 4);
          edge = true;
          for (int x = cx0; edge && x < cx1; ++x) edge = px(was + size_t(x) * 4) == before && px(row + size_t(x) * 4) != before;
        }
        if (edge) ++colArrived_[size_t(c)];
      }
    }
    }
  }
  const uint32_t most = uint32_t(kStaticShare * H);
  const size_t beforeStatic = staticCols_.size(), beforeWatch = watchCols_.size();
  const auto prevTrackRuns = trackRuns_;
  if (!watchCols_.empty()) {
    std::erase_if(staticCols_, [&](int c) { return colChanged_[size_t(c)] > most || colArrived_[size_t(c)] > 0; });
    const auto colMovedBlocks = [&](int c) {
      int n = 0;
      for (int r = 0; r < blockRowCount_; ++r) n += pageMoved_[size_t(r) * C + size_t(c)] != 0;
      return n;
    };
    std::erase_if(watchCols_, [&](int c) {
      return colArrived_[size_t(c)] >= 16 || (colChanged_[size_t(c)] > most && colMovedBlocks(c) >= 6);
    });
    if (staticCols_.size() != beforeStatic || watchCols_.size() != beforeWatch) staticRuns();
  }
  auto newEdges = computePaneEdges();
  updateDynamicEdges(f, d, newEdges, raw);
  newEdges.insert(newEdges.end(), dynamicEdges_.begin(), dynamicEdges_.end());
  if (newEdges != paneEdges_) {
    paneEdges_ = std::move(newEdges);
    std::erase_if(edgeStrips_, [&](const EdgeStrip& s) {
      return std::none_of(paneEdges_.begin(), paneEdges_.end(),
                          [&](const PaneEdge& e) { return e.sharedCell == s.cell; });
    });
    // If a dynamic shared edge was just discovered on a straightened frame
    // whose sharedCell was left unstraightened by UnevenLines, immediately
    // straighten its page-side sub-pixels [xFrom, xTo) in `straight_` so
    // recordEdgeStrips and compose see aligned pixels on this frame too.
    // `*work_`'s signature for cell 0 still reflects pre-straightened pixels
    // on this discovery frame, which is benign because cell 0 is blocked here.
    if (raw && shift_ && f.data == straight_.data()) {
      const size_t bytes = size_t(W) * 4;
      for (const PaneEdge& e : paneEdges_) {
        if (!e.dynamic || e.sharedCell < 0 || e.xFrom >= e.xTo) continue;
        const int c = e.sharedCell;
        const size_t span = size_t(e.xTo - e.xFrom) * 4;
        for (int y = 0; y < H; ++y) {
          const bool gone = y == shift_->gone;
          const int from = gone ? y : std::clamp(y + shift_->from[size_t(y)], 0, H - 1);
          if (from == y && !gone) continue;
          if (!shift_->stays[size_t(y) * C + size_t(c)] && !shift_->stays[size_t(from) * C + size_t(c)]) continue;
          const uint8_t* src = gone && !goneRow_.empty() ? goneRow_.data() : raw->row(from);
          std::memcpy(&straight_[size_t(y) * bytes + size_t(e.xFrom) * 4], src + size_t(e.xFrom) * 4, span);
        }
      }
    }
    closeMask();
    // Clear stale pane-side horizontal dilation in blocked_ on the boundary
    // frame where a static pane edge first becomes known, before compose runs.
    for (const PaneEdge& e : paneEdges_) {
      const int cp = e.pageCell;
      const int pageNb = cp + e.dir;
      for (int r = 0; r < blockRowCount_; ++r) {
        const size_t idx = size_t(r) * C + size_t(cp);
        if (!blocked_[idx] || closed_[idx] || stillNow_[idx]) continue;
        if (r > 0 && stillNow_[size_t(r - 1) * C + size_t(cp)]) continue;
        if (r + 1 < blockRowCount_ && stillNow_[size_t(r + 1) * C + size_t(cp)]) continue;
        if (pageNb >= 0 && pageNb < C && blocked_[size_t(r) * C + size_t(pageNb)]) continue;
        blocked_[idx] = 0;
      }
    }
  }
  recordEdgeStrips(f, d, lastPos_ + d);
  // Only now the watched pixels of this frame take the place of the last one's
  // (the rows above were still read as the frame before left them). Always keep
  // the two leftmost cells (0..1) current so a transient left-edge mark (e.g.
  // Konsole's scroll highlight bar, #3257) stays inspectable even after
  // watchCols_ empties.
  const int leftEdgePx = std::min(W, 2 * P);
  for (int y = 0; y < H; ++y) {
    uint8_t* dst = &staticPx_[size_t(y) * W * 4];
    const uint8_t* src = f.row(y);
    if (rowChanged_[size_t(y)]) {
      for (const auto& [first, past] : prevTrackRuns) {
        const int rx0 = first * P, rx1 = std::min(W, past * P);
        std::memcpy(dst + size_t(rx0) * 4, src + size_t(rx0) * 4, size_t(rx1 - rx0) * 4);
      }
    }
    if (leftEdgePx > 0) std::memcpy(dst, src, size_t(leftEdgePx) * 4);
  }
  exclWas_ = excl_;
}

void ScrollTracker::EdgeStrip::ensure(long long lo, long long hi, int cellPx) {
  if (hi <= lo) return;
  if (count == 0) {
    origin = lo;
    count = hi - lo;
    px.assign(size_t(count) * size_t(cellPx) * 4, 0);
    lvl.assign(size_t(count), 0);
    return;
  }
  if (lo >= origin && hi <= origin + count) return;
  const long long nlo = std::min(origin, lo), nhi = std::max(origin + count, hi);
  const long long n = nhi - nlo;
  std::vector<uint8_t> npx(size_t(n) * size_t(cellPx) * 4, 0);
  std::vector<uint8_t> nlvl(size_t(n), 0);
  const size_t at = size_t(origin - nlo);
  std::memcpy(&npx[at * size_t(cellPx) * 4], px.data(), px.size());
  std::memcpy(&nlvl[at], lvl.data(), lvl.size());
  px.swap(npx);
  lvl.swap(nlvl);
  origin = nlo;
  count = n;
}

ScrollTracker::EdgeStrip* ScrollTracker::edgeStripFor(int cell, bool create) {
  for (EdgeStrip& s : edgeStrips_)
    if (s.cell == cell) return &s;
  if (!create) return nullptr;
  edgeStrips_.push_back({});
  edgeStrips_.back().cell = cell;
  return &edgeStrips_.back();
}

const uint8_t* ScrollTracker::edgePixelAt(int cell, long long p) const {
  for (const EdgeStrip& s : edgeStrips_) {
    if (s.cell != cell) continue;
    if (s.count == 0 || p < s.origin || p >= s.origin + s.count) return nullptr;
    const size_t at = size_t(p - s.origin);
    if (!s.lvl[at]) return nullptr;
    return &s.px[at * size_t(opts_.cellPx) * 4];
  }
  return nullptr;
}

bool ScrollTracker::columnRepeats(int x) const {
  if (stepsSeen_.empty() || staticPx_.empty()) return false;
  const int H = height_, W = width_, P = opts_.cellPx, BR = opts_.blockRows, R = blockRowCount_, C = cells_;
  const int c = x / P;
  const auto at = [&](int y) { return px(&staticPx_[(size_t(y) * W + size_t(x)) * 4]); };
  const auto hid = [&](int y) { return excl_[size_t(std::min(y / BR, R - 1)) * C + size_t(c)] != 0; };
  const auto marked = [&](int y) {
    const uint32_t v = at(y);
    return (y > 0 && at(y - 1) != v) || (y + 1 < H && at(y + 1) != v);
  };
  bool any = false;
  for (int y = 0; y < H && !any; ++y) any = !hid(y) && marked(y);
  if (!any) return false;
  any = false;
  for (const int step : stepsSeen_) {
    if (step >= H) continue;
    long long same = 0, apart = 0;
    for (int y = 0; y + step < H; ++y) {
      if (hid(y) || hid(y + step) || !marked(y)) continue;
      ++(at(y) == at(y + step) && marked(y + step) ? same : apart);
    }
    if (same + apart == 0) continue;
    if (same <= apart) return false;
    any = true;
  }
  return any;
}

std::vector<ScrollTracker::PaneEdge> ScrollTracker::computePaneEdges() const {
  std::vector<PaneEdge> edges;
  if (staticOff_ || staticPairs_ < opts_.pinAfterSteps || staticRuns_.empty() || int(staticCols_.size()) == cells_) return edges;
  const int P = opts_.cellPx, W = width_, C = cells_, H = height_, BR = opts_.blockRows, R = blockRowCount_;
  const auto compared = [&](int c) { return c >= cellLo_ && c < cellHi_; };
  const auto colRepeats = [&](int c) {
    for (int x = c * P; x < std::min(W, (c + 1) * P); ++x)
      if (columnRepeats(x)) return true;
    return false;
  };
  // Mirror drawStaticColumns' ownEdge check: skip blank page-coloured margins
  // and gutters so only real side panes with their own ground or border stop
  // mask widening or allocate EdgeStrips.
  const auto ownEdge = [&](int x) {
    if (x < 0 || x >= W || staticPx_.empty()) return false;
    const int col = x / P;
    int rows = 0, page = 0;
    for (int y = 0; y < H; ++y) {
      const size_t bi = size_t(std::min(y / BR, R - 1)) * C + size_t(col);
      if (excl_[bi] || exclWas_[bi]) continue;
      ++rows;
      page += sameColour(px(&staticPx_[(size_t(y) * W + size_t(x)) * 4]), pageColour_);
    }
    return rows > 0 && 2 * page < rows;
  };
  const auto edgePx = [&](int x) { return !pxChanged_[size_t(x)] && !columnRepeats(x); };
  for (const auto& [raw0, raw1] : staticRuns_) {
    // Peel repeating scrolling columns (e.g. step == multiple of row period)
    // off the outer edges of a static run without scanning interior pane cols.
    int c0 = raw0, c1 = raw1;
    while (c1 > c0 && c1 < C && colRepeats(c1 - 1)) --c1;
    while (c0 < c1 && c0 > 0 && colRepeats(c0)) ++c0;
    if (c0 >= c1) continue;
    if (c1 < C && compared(c1)) {
      const int start = c1 * P, end = std::min(W, start + P);
      int x1 = start;
      while (x1 < end && edgePx(x1)) ++x1;
      if (x1 == start && ownEdge(x1 - 1)) {
        edges.push_back({-1, start, start, c1, +1});
      } else if (x1 > start && x1 < end && c1 + 1 < C && (!isStatic_[size_t(c1 + 1)] || colRepeats(c1 + 1)) &&
                 ownEdge(x1 - 1)) {
        edges.push_back({c1, x1, end, c1 + 1, +1});
      }
    }
    if (c0 > 0 && compared(c0 - 1)) {
      const int cell = c0 - 1;
      const int start = cell * P, end = std::min(W, start + P);
      int x0 = end;
      while (x0 > start && edgePx(x0 - 1)) --x0;
      if (x0 == end && ownEdge(x0)) {
        edges.push_back({-1, end, end, cell, -1});
      } else if (x0 < end && x0 > start && cell > 0 && (!isStatic_[size_t(cell - 1)] || colRepeats(cell - 1)) &&
                 ownEdge(x0)) {
        edges.push_back({cell, start, x0, cell - 1, -1});
      }
    }
  }
  return edges;
}

void ScrollTracker::updateDynamicEdges(const FrameView& f, int d, const std::vector<PaneEdge>& staticEdges,
                                       const FrameView* raw) {
  if (viewMoved_ || staticOff_ || staticPx_.empty()) {
    dynamicEdges_.clear();
    return;
  }
  if (d == 0) return;
  const int H = height_, W = width_, C = cells_, P = opts_.cellPx, BR = opts_.blockRows, R = blockRowCount_;
  if (C < 2) return;
  const int yLo = std::max(0, -d), yHi = std::min(H, H - d);
  if (yHi - yLo < opts_.minEvidenceRows) return;
  const auto staticTouches = [&](int col) {
    for (const PaneEdge& e : staticEdges)
      if (e.sharedCell == col || e.pageCell == col) return true;
    return false;
  };
  int pageRow0 = 0, pageRow1 = R - 1;
  while (pageRow0 < R && !pageRows_[size_t(pageRow0)]) ++pageRow0;
  while (pageRow1 >= 0 && !pageRows_[size_t(pageRow1)]) --pageRow1;
  const bool hasPageRows = pageRow0 <= pageRow1;
  const int rLo = hasPageRows ? pageRow0 : 0, rHi = hasPageRows ? pageRow1 + 1 : R;
  const auto colBlk = [&](int col) {
    int n = 0;
    for (int r = rLo; r < rHi; ++r) {
      const size_t idx = size_t(r) * C + size_t(col);
      n += (pinned_[idx] || stillNow_[idx]);
    }
    return n;
  };
  // Fast exit on the common case where cell 0 is not blocked and no dynamic
  // edge is active yet: zero pixel work per frame. Only cell 0 is checked
  // (the right edge C - 1 sits in the scrollbar margin and is left alone).
  const bool checkLeft = !isStatic_[0] && !staticTouches(0) && !staticTouches(1);
  const int leftBlk = checkLeft ? colBlk(0) : 0;
  if (dynamicEdges_.empty() && leftBlk < 2) return;
  // When UnevenLines straightened this frame but left cell `c` unstraightened
  // (shift_->stays), sample `raw` at `y + shift_->from[y]` to inspect the exact
  // aligned pixels that straightening would place in `c`.
  const auto alignedRow = [&](int c, int y) -> const uint8_t* {
    if (raw && shift_) {
      if (y == shift_->gone && !goneRow_.empty()) return goneRow_.data();
      const int from = std::clamp(y + shift_->from[size_t(y)], 0, H - 1);
      if (from != y && (shift_->stays[size_t(y) * C + size_t(c)] || shift_->stays[size_t(from) * C + size_t(c)]))
        return raw->row(from);
    }
    return f.row(y);
  };
  struct ColEval {
    int rows = 0, agree = 0;
    int blockedTotal = 0, blockedMatch = 0, blockedPageBg = 0;
    int texRows = 0, texAgree = 0;
    bool aborted = false;
    bool ok(int minRows) const {
      if (aborted || rows < minRows) return false;
      if (agree * 20 < rows * 19) return false;
      if (blockedTotal > 0) {
        if (blockedMatch * 20 < blockedTotal * 19) return false;
        if (texRows == 0 ? blockedPageBg * 2 < blockedTotal : blockedPageBg * 20 < blockedTotal) return false;
      }
      if (texRows > 0 && texAgree * 10 < texRows * 9) return false;
      return true;
    }
  };
  const auto evalCol = [&](int c, int cp, int x) {
    ColEval ev;
    const int maxBad = std::max(4, (yHi - yLo) / 20);
    int bad = 0;
    for (int y = yLo; y < yHi; ++y) {
      if (raw && shift_ && y == shift_->gone) continue;
      const int brow = std::min(y / BR, R - 1), bref = std::min((y + d) / BR, R - 1);
      if (hasPageRows && (brow < pageRow0 || brow > pageRow1 || bref < pageRow0 || bref > pageRow1)) continue;
      const size_t bi = size_t(brow) * C + size_t(c), biRef = size_t(bref) * C + size_t(c);
      const size_t bp = size_t(brow) * C + size_t(cp), bpRef = size_t(bref) * C + size_t(cp);
      if (excl_[bi] || exclWas_[biRef] || excl_[bp] || exclWas_[bpRef]) continue;
      if (ghost_[bp] || ghost_[bpRef]) continue;
      if (pinned_[bp] || stillNow_[bp] || pinned_[bpRef] || stillNow_[bpRef]) continue;
      const uint32_t curPx = px(alignedRow(c, y) + size_t(x) * 4);
      const uint32_t prevPx = px(&staticPx_[(size_t(y + d) * W + size_t(x)) * 4]);
      const bool ok = sameColour(curPx, prevPx);
      ++ev.rows;
      ev.agree += ok;
      if (!ok && ++bad > maxBad) {
        ev.aborted = true;
        return ev;
      }
      if (pinned_[bi] || stillNow_[bi] || pinned_[biRef] || stillNow_[biRef]) {
        ++ev.blockedTotal;
        ev.blockedMatch += ok;
        ev.blockedPageBg += pageBackgroundColour(curPx);
      }
      const bool tex = (y > yLo && !sameColour(curPx, px(alignedRow(c, y - 1) + size_t(x) * 4))) ||
                       (y + 1 < yHi && !sameColour(curPx, px(alignedRow(c, y + 1) + size_t(x) * 4)));
      if (tex) {
        ++ev.texRows;
        ev.texAgree += ok;
      }
    }
    return ev;
  };
  // Maintain existing dynamic edge on cell 0: drop if a static edge took over
  // or its page-side sub-strip stops agreeing with the page's motion. Only
  // require pixel agreement here (not blockedPageBg, which can dip to 0 on a
  // single step where only a glyph stem is blocked).
  std::vector<PaneEdge> kept;
  bool hasLeft = false;
  for (PaneEdge e : dynamicEdges_) {
    const int c = e.sharedCell, cp = e.pageCell;
    if (c != 0 || cp != 1 || staticTouches(0) || staticTouches(1) || isStatic_[0]) continue;
    int xf = e.xFrom, xt = e.xTo;
    const auto stillAgrees = [&](int x) {
      const ColEval ev = evalCol(0, 1, x);
      if (ev.aborted) return false;
      return ev.rows < opts_.minEvidenceRows || ev.agree * 10 >= ev.rows * 9;
    };
    int x = xt;
    while (x > xf && stillAgrees(x - 1)) --x;
    xf = x;
    if (xf >= xt) continue;
    e.xFrom = xf;
    hasLeft = true;
    kept.push_back(e);
  }
  // Discover a new dynamic edge on cell 0: a blocked non-static left-edge cell
  // whose outer pixel(s) carry a transient/moving mark (e.g. Konsole's
  // scroll-highlight bar, #3257) while its page-facing pixel(s) scroll cleanly
  // with textured content matching staticPx_[y + d].
  const auto colRepeats = [&](int col) {
    for (int x = col * P; x < std::min(W, (col + 1) * P); ++x)
      if (columnRepeats(x)) return true;
    // At fractional display scales (UnevenLines), a repeating prefix column
    // (e.g. "2026-12-23" in a terminal log) shifts by d or d+1 on the raw first
    // screen so columnRepeats(x) can miss it, while the straightened frame f
    // still matches staticPx_ pixel-for-pixel at y + d.
    if (shift_) {
      for (int x = col * P; x < std::min(W, (col + 1) * P); ++x) {
        int tex = 0, agree = 0;
        for (int y = yLo; y < yHi; ++y) {
          const uint32_t curPx = px(f.row(y) + size_t(x) * 4);
          const bool marked = (y > yLo && !sameColour(curPx, px(f.row(y - 1) + size_t(x) * 4))) ||
                              (y + 1 < yHi && !sameColour(curPx, px(f.row(y + 1) + size_t(x) * 4)));
          if (!marked) continue;
          ++tex;
          agree += sameColour(curPx, px(&staticPx_[(size_t(y + d) * W + size_t(x)) * 4]));
        }
        if (tex >= opts_.minEvidenceRows && agree * 10 >= tex * 9) return true;
      }
    }
    return false;
  };
  if (checkLeft && !hasLeft && leftBlk >= 2 && (!isStatic_[1] || colRepeats(1)) && colBlk(1) < leftBlk) {
    const int x1 = std::min(W, P);
    int xf = x1, texAgreeSum = 0;
    bool sawBlocked = false;
    for (int x = x1; x > 0; --x) {
      const ColEval ev = evalCol(0, 1, x - 1);
      if (!ev.ok(opts_.minEvidenceRows)) break;
      xf = x - 1;
      texAgreeSum += ev.texAgree;
      sawBlocked |= ev.blockedTotal > 0;
    }
    if (xf > 0 && xf < x1 && sawBlocked && texAgreeSum >= opts_.minEvidenceRows)
      kept.push_back({0, xf, x1, 1, +1, true});
  }
  dynamicEdges_ = std::move(kept);
}

void ScrollTracker::paneNoCross(std::vector<uint8_t>& fromLeft, std::vector<uint8_t>& fromRight) const {
  fromLeft.assign(size_t(cells_), 0);
  fromRight.assign(size_t(cells_), 0);
  for (const PaneEdge& e : paneEdges_) {
    if (e.pageCell < 0 || e.pageCell >= cells_) continue;
    if (e.dir > 0) fromLeft[size_t(e.pageCell)] = 1;
    else if (e.dir < 0) fromRight[size_t(e.pageCell)] = 1;
  }
}

void ScrollTracker::recordEdgeStrips(const FrameView& f, int d, long long pos) {
  if (d == 0 || viewMoved_ || staticOff_ || paneEdges_.empty()) return;
  const int H = height_, W = width_, C = cells_, P = opts_.cellPx, BR = opts_.blockRows, R = blockRowCount_;
  const int yLo = std::max(0, -d), yHi = std::min(H, H - d);
  if (yHi <= yLo) return;
  const int B = int(bandLo_.size()) - 1;
  for (const PaneEdge& e : paneEdges_) {
    if (e.sharedCell < 0 || e.xFrom >= e.xTo) continue;
    const int c = e.sharedCell, cp = e.pageCell;
    int band = 0;
    if (hasDyn_)
      for (int k = 0; k < B; ++k)
        if (c >= (k == 0 ? 0 : bandLo_[size_t(k)]) && c < (k == B - 1 ? C : bandLo_[size_t(k) + 1])) {
          band = k;
          break;
        }
    EdgeStrip* strip = edgeStripFor(c, true);
    const long long pLo = std::max(pos + yLo, allowLo_), pHi = std::min(pos + yHi, allowHi_);
    if (pHi <= pLo) continue;
    const long long nlo = strip->count ? std::min(strip->origin, pLo) : pLo;
    const long long nhi = strip->count ? std::max(strip->origin + strip->count, pHi) : pHi;
    if (nhi - nlo > opts_.maxOutputRows + 2LL * H) continue;
    strip->ensure(pLo, pHi, P);
    const int x0 = c * P, nPx = std::min(W - x0, P);
    for (int y = yLo; y < yHi; ++y) {
      const long long p = pos + y;
      if (p < pLo || p >= pHi) continue;
      const size_t at = size_t(p - strip->origin);
      if (strip->lvl[at] >= 2) continue;
      const int brow = std::min(y / BR, R - 1), bref = std::min((y + d) / BR, R - 1);
      const size_t bi = size_t(brow) * C + size_t(c), biRef = size_t(bref) * C + size_t(c);
      const size_t bp = size_t(brow) * C + size_t(cp), bpRef = size_t(bref) * C + size_t(cp);
      if (excl_[bi] || exclWas_[biRef] || (e.dynamic ? (ghost_[bp] || ghost_[bpRef]) : (ghost_[bi] || ghost_[biRef]))) continue;
      if (blocked_[size_t(brow) * C + size_t(cp)] || blocked_[size_t(bref) * C + size_t(cp)]) continue;
      if (hasDyn_ && store_->has(p) && store_->isDyn(p, band)) continue;
      const uint8_t* curRow = f.row(y);
      const uint8_t* prevRow = &staticPx_[size_t(y + d) * W * 4];
      bool agree = true;
      for (int x = e.xFrom; x < e.xTo && agree; ++x)
        agree = sameColour(px(curRow + size_t(x) * 4), px(prevRow + size_t(x) * 4));
      if (!agree) continue;
      std::memcpy(&strip->px[at * size_t(P) * 4], curRow + size_t(x0) * 4, size_t(nPx) * 4);
      strip->lvl[at] = 2;
    }
  }
}

// The static columns, drawn over whatever the votes and the fills left in
// them, run by run of neighbouring columns (a pane). The pane's plain row is
// each pixel column's commonest colour over the rows the page moves through,
// in the topmost and the bottommost frame (a border down the pane's side is
// its own column's colour; a column with no colour in most of its rows, a
// picture's, takes the pane's). The seam is where the pane's longest run of
// plain rows ends: what is above it is drawn at the image's top as the topmost
// frame shows it, what is under it (a widget pinned at the pane's foot, the
// window's edge) at the image's end as the bottommost frame shows it, and the
// plain row between. A pane with no such gap (a list down its whole height) is
// at the top, as the first screen shows it, over its plain row; only what is
// thin at its foot goes to the end.
void ScrollTracker::drawStaticColumns(const std::vector<uint8_t>& anchored, const std::vector<uint64_t>& fromFrames,
                                      const std::vector<uint64_t>& gaps, std::vector<uint8_t>* drawnCols) {
  const int C = cells_, R = blockRowCount_, P = opts_.cellPx, BR = opts_.blockRows, H = height_, W = width_;
  if (staticOff_ || watchCols_.empty() || int(watchCols_.size()) == C || staticPairs_ < kStaticMinPairs) return;
  const FrameCopy& top = topCopy_;
  const FrameCopy& bot = bottomCopy_;
  if (!top.syncedAt || !bot.syncedAt || bot.pos <= top.pos) return;
  // The columns the page was proved to move in (never static, whatever their
  // cells did), and the rows of the screen it moves through: those in which
  // a pair proved it in two such columns or more. (learn's votes never reach
  // the rows a step away from the frame's far edge; compose's proofs mark
  // both ends of a move.)
  int g0 = R, g1 = -1;
  std::vector<uint8_t> pageCol(static_cast<size_t>(C), 0);
  for (int i = 0; i < R * C; ++i)
    if (pageMoved_[size_t(i)]) pageCol[size_t(i % C)] = 1;
  for (int r = 0; r < R; ++r) {
    int proved = 0;
    for (int c = 0; c < C; ++c) proved += pageCol[size_t(c)] && (proofAt_[size_t(r) * C + c] || pageMoved_[size_t(r) * C + c]);
    if (proved < 2) continue;
    g0 = std::min(g0, r);
    g1 = std::max(g1, r);
  }
  if (g1 < 0) return;
  const int y0 = g0 * BR;
  const int gap = std::max(kStaticGap, H / 12);
  const auto at = [&](const FrameCopy& copy, int x, int y) { return px(&copy.px[(size_t(y) * W + size_t(x)) * 4]); };
  // Not what the excluded rectangle covered in that frame (put.gd's own bar).
  const auto hid = [&](const FrameCopy& copy, int x, int y) {
    return copy.excl[size_t(std::min(y / BR, R - 1)) * C + size_t(x / P)] != 0;
  };
  // A page that repeats at every step it made (a table of equal rows scrolled
  // by whole rows) changes at no place of the screen either. It is told from a
  // pane by looking like itself a step away: a pixel column repeats when, at
  // every step, most of its pixels that differ from the one above or below
  // show the same a step further down, there too beside one that differs. A
  // pane's text does not look like the text a step under it; a plain column
  // says nothing and does not count.
  const auto marked = [&](int x, int y) {
    const uint32_t v = at(top, x, y);
    return (y > 0 && at(top, x, y - 1) != v) || (y + 1 < H && at(top, x, y + 1) != v);
  };
  const auto repeats = [&](int x) {
    bool any = false;
    for (int y = 0; y < H && !any; ++y) any = !hid(top, x, y) && marked(x, y);
    if (!any) return false;  // a plain column
    any = false;
    for (const int step : stepsSeen_) {
      if (step >= H) continue;
      long long same = 0, apart = 0;
      for (int y = 0; y + step < H; ++y) {
        if (hid(top, x, y) || hid(top, x, y + step) || !marked(x, y)) continue;
        ++(at(top, x, y) == at(top, x, y + step) && marked(x, y + step) ? same : apart);
      }
      if (same + apart == 0) continue;
      if (same <= apart) return false;
      any = true;
    }
    return any;
  };
  // A pane's column: static, not one the page was proved to move in, and with
  // no pixel column that repeats (a dashed rule one pixel wide down a table is
  // the page's too). The proofs go by brightness, and in a pane's list two
  // entries a step apart can look alike in one cell: a static column or two
  // the page was "proved" to move in, with a pane's column on either side, is
  // the pane's all the same (a pane cut there gets two seams), as long as no
  // cell of it ever changed where the pane's column beside it did not change
  // in the same row: what crosses the pane (a status line) changes them all,
  // something of the page's alone in that column (a mark in a gutter between
  // empty margins) changes only its own.
  enum : uint8_t { kNoPane, kPane, kProved };
  std::vector<uint8_t> kind(static_cast<size_t>(C), kNoPane);
  // A non-static watched column (nothing ever arrived by the page's step, and
  // the page was never proved to move in it) still belongs to a persistent
  // non-page side pane (such as an independent comments drawer that refreshes
  // its list when the main feed advances) when it carries pinned chrome and
  // either has its own non-page ground colour or textured content in both the
  // topmost and bottommost frames (excluding dismissed frame-0 notices over an
  // empty page margin) (#2510).
  const auto persistentPaneCol = [&](int c) {
    int pinnedBlocks = 0, movedBlocks = 0;
    for (int r = 0; r < R; ++r) {
      pinnedBlocks += closed_[size_t(r) * C + size_t(c)] != 0;
      movedBlocks += pageMoved_[size_t(r) * C + size_t(c)] != 0;
    }
    if (pinnedBlocks == 0 || movedBlocks > 3 || colArrived_[size_t(c)] > 4) return false;
    const int cx0 = c * P, cx1 = std::min(W, (c + 1) * P);
    const auto modalBg = [&](const FrameCopy& copy, int& bestCount) {
      std::unordered_map<uint32_t, int> counts;
      for (int y = y0; y < H; y += 2)
        for (int x = cx0; x < cx1; x += 2)
          if (!hid(copy, x, y)) ++counts[at(copy, x, y)];
      uint32_t bgCol = pageColour_;
      bestCount = 0;
      for (const auto& [colour, count] : counts)
        if (count > bestCount || (count == bestCount && colour < bgCol)) {
          bestCount = count;
          bgCol = colour;
        }
      return bgCol;
    };
    int topBest = 0, botBest = 0;
    const uint32_t topBg = modalBg(top, topBest);
    const uint32_t botBg = modalBg(bot, botBest);
    if (topBest == 0 || botBest == 0 || !sameColour(topBg, botBg)) return false;
    if (!sameColour(topBg, pageColour_)) return true;
    if (pageCol[size_t(c)] || colArrived_[size_t(c)] > 0) return false;
    int topTex = 0, botTex = 0;
    for (int y = y0; y < H && (topTex < 8 || botTex < 8); ++y) {
      bool tDiff = false, bDiff = false;
      for (int x = cx0; x < cx1; ++x) {
        if (!tDiff && !hid(top, x, y) && !sameColour(at(top, x, y), topBg)) tDiff = true;
        if (!bDiff && !hid(bot, x, y) && !sameColour(at(bot, x, y), botBg)) bDiff = true;
      }
      topTex += tDiff;
      botTex += bDiff;
    }
    return topTex >= 8 && botTex >= 8;
  };
  for (const int c : watchCols_) {
    bool repeating = false;
    for (int x = c * P; !repeating && x < std::min(W, (c + 1) * P); ++x) repeating = repeats(x);
    if (repeating) continue;
    if (isStatic_[size_t(c)]) {
      kind[size_t(c)] = pageCol[size_t(c)] ? kProved : kPane;
    } else if (persistentPaneCol(c)) {
      kind[size_t(c)] = kPane;
    }
  }
  for (int c = 1; c < C;) {
    if (kind[size_t(c)] != kProved) {
      ++c;
      continue;
    }
    int e = c;
    while (e < C && kind[size_t(e)] == kProved) ++e;
    bool heal = e - c <= 2 && e < C && kind[size_t(c - 1)] == kPane && kind[size_t(e)] == kPane;
    for (int y = 0; heal && y < H; ++y) {
      const uint8_t* ever = &everChanged_[size_t(y) * C];
      for (int k = c; heal && k < e; ++k) heal = !ever[k] || ever[c - 1] || ever[e];
    }
    if (heal) std::fill(kind.begin() + c, kind.begin() + e, uint8_t(kPane));
    c = e;
  }
  // Each pane's own measures first. A part pinned at the image's end can lie
  // across two panes with only a column or two between them, cut there by a
  // column the page moves in (a box that floats over a list, with what stands
  // beside its end): such panes take the part's foot together, so that the
  // part stays in one piece. Otherwise every pane has its own seam.
  struct Pane {
    int c0 = 0, c1 = 0, x0 = 0, x1 = 0;
    std::vector<uint32_t> bg;              // its plain row, per pixel column
    std::vector<uint8_t> plain, plainBot;  // per screen row
    int foot = -1;                         // the first row of a pinned part's filled surface in it, or -1
    int seam = 0;                          // by its plain rows at first, then with the foot
  };
  std::vector<Pane> panes;
  std::vector<uint32_t> column;
  std::vector<uint8_t> sure;
  for (int k = 0; k < C;) {
    if (kind[size_t(k)] != kPane) {
      ++k;
      continue;
    }
    int e = k;
    while (e < C && kind[size_t(e)] == kPane) ++e;
    const int c0 = k, c1 = e;
    k = e;
    Pane pane;
    // The pane's own edge, inside the cell beside the run (the last pixels of
    // a pane and the border down its side): the pixel columns there, from the
    // run outwards, in which no pixel changed in any placed frame and which do
    // not repeat. That cell was watched all along: it was in a run itself
    // until it left.
    int x0 = c0 * P, x1 = std::min(W, c1 * P);
    const auto edge = [&](int x) { return !pxChanged_[size_t(x)] && !repeats(x); };
    for (int x = c0 * P - 1; c0 > 0 && x >= (c0 - 1) * P && edge(x); --x) x0 = x;
    for (int x = c1 * P; c1 < C && x < std::min(W, (c1 + 1) * P) && edge(x); ++x) x1 = x + 1;
    const int n = x1 - x0;
    // The pane's plain row.
    std::vector<uint32_t>& bg = pane.bg;
    bg.assign(static_cast<size_t>(n), 0);
    sure.assign(static_cast<size_t>(n), 0);
    std::unordered_map<uint32_t, long long> paneCount;
    for (int x = x0; x < x1; ++x) {
      column.clear();
      for (int y = y0; y < H; ++y) {
        if (!hid(top, x, y)) column.push_back(at(top, x, y));
        if (!hid(bot, x, y)) column.push_back(at(bot, x, y));
      }
      if (column.empty()) continue;
      std::sort(column.begin(), column.end());
      size_t best = 0, run = 0;
      for (size_t i = 0; i < column.size();) {
        size_t j = i;
        while (j < column.size() && column[j] == column[i]) ++j;
        if (j - i > run) {
          run = j - i;
          best = i;
        }
        i = j;
      }
      bg[size_t(x - x0)] = column[best];
      sure[size_t(x - x0)] = 2 * run >= column.size();
      if (sure[size_t(x - x0)]) paneCount[column[best]] += static_cast<long long>(run);
    }
    uint32_t ground = pageColour_;
    long long paneBest = 0;
    for (const auto& [colour, count] : paneCount)
      if (count > paneBest || (count == paneBest && colour < ground)) {
        paneBest = count;
        ground = colour;
      }
    // A pane with no colour of its own in any column (a picture down its
    // whole height) is left as it was drawn.
    if (paneBest == 0) continue;
    for (int i = 0; i < n; ++i)
      if (!sure[size_t(i)]) bg[size_t(i)] = ground;
    // Its plain rows: the plain row itself in both frames, but for two pixels
    // in a hundred (the desktop beside the window, a pixel or two wide; none
    // in a pane only a few pixels wide). A row the excluded rectangle hid in
    // both frames over half the pane or more shows too little to be plain.
    // (plainBot: the same of the bottommost frame alone, 1 plain, 0 not plain,
    // 2 too little of the row shown in that frame to tell.)
    std::vector<uint8_t>& plain = pane.plain;
    std::vector<uint8_t>& plainBot = pane.plainBot;
    plain.assign(static_cast<size_t>(H), 0);
    plainBot.assign(static_cast<size_t>(H), 0);
    const int allowed = std::min(std::max(2, n / 50), n / 8);
    for (int y = y0; y < H; ++y) {
      int off = 0, seen = 0, offBot = 0, seenBot = 0;
      for (int x = x0; x < x1 && (off <= allowed || offBot <= allowed); ++x) {
        const bool t = !hid(top, x, y), b = !hid(bot, x, y);
        const bool lower = b && !sameColour(at(bot, x, y), bg[size_t(x - x0)]);
        seen += t || b;
        seenBot += b;
        off += (t && !sameColour(at(top, x, y), bg[size_t(x - x0)])) || lower;
        offBot += lower;
      }
      plain[size_t(y)] = off <= allowed && 2 * seen >= n;
      plainBot[size_t(y)] = offBot > allowed ? 0 : 2 * seenBot >= n ? 1 : 2;
    }
    // But what the rules for pinned parts already draw at the image's end in
    // these columns (a box floating over the pane's foot, a widget there, the
    // window's edge) goes there here too, whole: the seam is the top of the
    // highest such part, moved up over what is not plain right above it (the
    // widget's own plain top, a box's shadow) where plain rows are near. Plain
    // in the bottommost frame, which the part is drawn from: what the topmost
    // frame shows above it (the last entries of a list, something that lay
    // over them when the capture began) is not the part's. A
    // part counts from the row where it lies in two of the pane's columns and
    // an eighth of them or more (in a pane one column wide, in that one): the
    // block-wide rim of a part beside the pane is not in it.
    // And only a part with a ground of its own is a foot: one of its 8-row
    // blocks holds a filled surface in the bottommost frame. That is a
    // stretch of the part's cells a cell wide (8 neighbouring pixel columns)
    // that shows something other than the pane's plain row in every pixel, in
    // at least three pixel rows of the block (a box, a picture, a widget on
    // another colour, also one a few rows high across two blocks, and the end
    // of a box with its shadow and other things beside it). An entry of the
    // pane's own list is text on the pane's ground: the plain row shows
    // between and inside its letters, a letter's stem is narrower than a
    // cell, and it stays with the list above it, whichever of the entries
    // the rules for pinned parts happened to take as pinned at the end. The
    // seam goes to the first row of such a surface.
    {
      const int need = std::min(c1 - c0, std::max(2, (c1 - c0) / 8));
      std::vector<uint8_t> part(static_cast<size_t>(n));
      std::vector<int> filled(static_cast<size_t>(n)), firstRow(static_cast<size_t>(n));
      // The first row of a filled surface in the part's block row r, or -1.
      const auto groundTop = [&](int r) {
        const int ya = r * BR, yb = std::min(H, (r + 1) * BR);
        std::fill(part.begin(), part.end(), 0);
        for (int c = c0; c < c1; ++c)
          if (anchored[size_t(r) * C + c] == 2) std::fill(part.begin() + (c * P - x0), part.begin() + (std::min(W, (c + 1) * P) - x0), 1);
        // Per pixel column: the rows in which it ends 8 such pixels in a row, and the first of them.
        std::fill(filled.begin(), filled.end(), 0);
        for (int y = ya; y < yb; ++y) {
          int run = 0;
          for (int i = 0; i < n; ++i) {
            const int x = x0 + i;
            run = part[size_t(i)] && !hid(bot, x, y) && !sameColour(at(bot, x, y), bg[size_t(i)]) ? run + 1 : 0;
            if (run < P) continue;
            if (filled[size_t(i)]++ == 0) firstRow[size_t(i)] = y;
          }
        }
        int first = -1;
        for (int i = 0; i < n; ++i)
          if (filled[size_t(i)] >= kStaticGroundRows && (first < 0 || firstRow[size_t(i)] < first)) first = firstRow[size_t(i)];
        return first;
      };
      for (int r = 0; r < R && pane.foot < 0; ++r) {
        int feet = 0;
        for (int c = c0; c < c1; ++c) feet += anchored[size_t(r) * C + c] == 2;
        if (feet >= need) pane.foot = groundTop(r);
      }
      // A floating pane whose bottom ends with a solid page-background outer
      // margin touching the frame's bottom edge (e.g. a rounded sidebar card
      // over the page ground) has its foot at the top of that margin (#2510).
      if (pane.foot < 0) {
        int marginTop = H;
        for (int y = H - 1; y > y0 && H - y <= H / 8; --y) {
          int seenT = 0, offT = 0, seenB = 0, offB = 0;
          for (int i = 0; i < n; ++i) {
            if (sameColour(bg[size_t(i)], pageColour_)) continue;
            const int x = x0 + i;
            if (!hid(top, x, y)) {
              ++seenT;
              offT += sameColour(at(top, x, y), pageColour_);
            }
            if (!hid(bot, x, y)) {
              ++seenB;
              offB += sameColour(at(bot, x, y), pageColour_);
            }
          }
          if (seenT >= P && seenB >= P && 4 * offT >= 3 * seenT && 4 * offB >= 3 * seenB) marginTop = y;
          else break;
        }
        if (H - marginTop >= kStaticGroundRows && marginTop > y0) {
          pane.foot = marginTop;
          // If a pinned bottom widget (e.g. a composer input on the pane's own
          // ground, above a thin padding strip) sits directly above the outer
          // margin, start the foot at its top so the composer renders once at
          // the bottom of the taller pane (#2510).
          const int maxPad = std::max(2 * BR, H / 32);
          int pad = 0, y = marginTop - 1;
          while (y > y0 && pad < maxPad && pane.plainBot[size_t(y)] == 1) {
            --y;
            ++pad;
          }
          if (y > y0 && pane.plainBot[size_t(y)] == 0) {
            const int r = y / BR;
            int feet = 0;
            for (int c = c0; c < c1; ++c) feet += anchored[size_t(r) * C + c] == 2;
            if (feet >= need) {
              const int maxWidget = std::max(6 * BR, H / 8);
              int wTop = y;
              while (wTop > y0 && marginTop - wTop < maxWidget && pane.plainBot[size_t(wTop - 1)] == 0) --wTop;
              if (wTop > y0 && pane.plainBot[size_t(wTop - 1)] == 1) pane.foot = wTop;
            }
          }
        }
      }
    }
    pane.c0 = c0;
    pane.c1 = c1;
    pane.x0 = x0;
    pane.x1 = x1;
    panes.push_back(std::move(pane));
  }
  // Each pane's seam by its own plain rows.
  for (Pane& pane : panes) {
    const std::vector<uint8_t>& plain = pane.plain;
    // The seam: the end of the pane's longest run of plain rows when that is
    // a real gap (the lowest of equals). Else the end of its lowest plain rows
    // when what lies under them is thin. Else the frame's end: the whole pane
    // at the top, once.
    int seam = H;
    int best = 0, bestEnd = H, lowestEnd = -1;
    for (int y = y0; y < H;) {
      if (!plain[size_t(y)]) {
        ++y;
        continue;
      }
      int e2 = y;
      while (e2 < H && plain[size_t(e2)]) ++e2;
      if (e2 - y >= best) {
        best = e2 - y;
        bestEnd = e2;
      }
      lowestEnd = e2;
      y = e2;
    }
    if (best >= gap) seam = bestEnd;
    else if (lowestEnd >= 0 && H - lowestEnd <= kStaticTail) seam = lowestEnd;
    pane.seam = seam;
  }
  // Then the foot, for a pane alone or for the panes one pinned part lies
  // across: no more than two columns between them, and in some block row the
  // rules for pinned parts draw at the image's end in the last column of the
  // one, the first of the next and every column between. The highest of
  // their feet below the top of the page's rows is the foot of all of them,
  // and the climb goes by the rows that are not plain in any of them.
  const auto crossed = [&](const Pane& left, const Pane& right) {
    if (right.c0 - left.c1 > 2) return false;
    for (int r = 0; r < R; ++r) {
      bool all = true;
      for (int c = left.c1 - 1; all && c <= right.c0; ++c) all = anchored[size_t(r) * C + c] == 2;
      if (all) return true;
    }
    return false;
  };
  std::vector<uint8_t> plainBot(static_cast<size_t>(H));
  for (size_t first = 0; first < panes.size();) {
    size_t past = first + 1;
    while (past < panes.size() && crossed(panes[past - 1], panes[past])) ++past;
    int foot = -1;
    for (size_t i = first; i < past; ++i)
      if (panes[i].foot > y0 && (foot < 0 || panes[i].foot < foot)) foot = panes[i].foot;
    if (foot > y0) {
      for (int y = y0; y < H; ++y) {
        uint8_t lower = 1;
        for (size_t i = first; i < past; ++i) {
          const uint8_t v = panes[i].plainBot[size_t(y)];
          if (v == 0) lower = 0;
          else if (v == 2 && lower != 0) lower = 2;
        }
        plainBot[size_t(y)] = lower;
      }
      int seam = foot;
      // Up over rows that are not plain; a row the frame shows too little of stops it.
      int up = seam;
      const int reach = std::max(2 * BR, H / 16);
      while (up > y0 && seam - up < reach && plainBot[size_t(up - 1)] == 0) --up;
      if (up > y0 && plainBot[size_t(up - 1)] == 1) seam = up;
      for (size_t i = first; i < past; ++i) panes[i].seam = seam;
    }
    first = past;
  }
  // The cells a pane shares with the page (its edge falls inside them): the
  // pixel columns [from, to) of the cell are the page's, `beside` the page's
  // pixel column next to them.
  struct Shared {
    int cell, from, to, beside;
    bool allowSmear = true;
    std::set<uint32_t> marginColours{};
  };
  std::vector<Shared> shared;
  const auto isPane = [&](int c) { return kind[size_t(c)] == kPane; };
  std::vector<uint8_t> bgRow, buf;
  for (const Pane& pane : panes) {
    const int c0 = pane.c0, c1 = pane.c1, x0 = pane.x0, x1 = pane.x1, n = x1 - x0, seam = pane.seam;
    const std::vector<uint32_t>& bg = pane.bg;
    // A cell that changed in the last moving pair where the step had just
    // uncovered it may be the page's, seen once (a label in an empty margin
    // that only the last frame showed): the frames' own painting has it at its
    // page row. Where this pass would draw something else there, the pane is
    // left as the other rules drew it. (A mark that went from the pane in
    // that frame leaves what the pass draws anyway.)
    {
      // What the pass draws at page row p, pixel column x.
      const auto drawn = [&](long long p, int x) {
        const long long yt = p - top.pos, yb = p - bot.pos;
        const FrameCopy* from = yt < seam ? &top : yb >= seam ? &bot : nullptr;
        const long long y = from == &top ? yt : yb;
        if (!from || y < 0 || y >= H || hid(*from, x, int(y))) return bg[size_t(x - x0)];
        return at(*from, x, int(y));
      };
      bool lost = false;
      for (const auto& [y, c] : freshCells_) {
        if (c < c0 || c >= c1) continue;
        for (int x = c * P; !lost && x < std::min(W, (c + 1) * P); ++x)
          lost = px(&staticPx_[(size_t(y) * W + size_t(x)) * 4]) != drawn(lastPos_ + y, x);
        if (lost) break;
      }
      if (lost) continue;
    }
    if (drawnCols && drawnCols->size() == size_t(C)) {
      const int colLo = x1 > x0 ? std::min(c0, x0 / P) : c0;
      const int colHi = x1 > x0 ? std::max(c1, std::min(C, (x1 + P - 1) / P)) : c1;
      for (int c = colLo; c < colHi; ++c) (*drawnCols)[size_t(c)] = 1;
    }
    // The cell at each side that the pane's edge falls in. (A pane that ends
    // on a cell's edge leaves the cell beside it whole to the page.) Not in
    // the side margins: what is static there is a scroll bar's track, and the
    // cell beside it holds the thumb in whichever frame is copied.
    // And only where the pane's last pixel column there is a pane's to the
    // eye: not the page's colour in most of its rows (a border, the pane's
    // own ground). An empty margin runs on into the cell where the page's
    // text begins as far as nothing ever changed; that is the page's margin,
    // and the cell is the page's.
    const auto compared = [&](int c) { return c >= cellLo_ && c < cellHi_; };
    const auto ownEdge = [&](int x) {
      int rows = 0, page = 0;
      for (int y = 0; y < H; ++y)
        for (const FrameCopy* copy : {&top, &bot}) {
          if (hid(*copy, x, y)) continue;
          ++rows;
          page += sameColour(at(*copy, x, y), pageColour_);
        }
      return rows > 0 && 2 * page < rows;
    };
    if (x1 % P != 0 && x1 < W) {
      const int cell = x1 / P, end = std::min(W, (cell + 1) * P);
      if (end < W && compared(cell) && !isPane(cell) && !isPane(cell + 1) && ownEdge(x1 - 1)) shared.push_back({cell, x1, end, end});
    }
    if (x0 % P != 0) {
      const int cell = x0 / P;
      if (cell > 0 && compared(cell) && !isPane(cell) && !isPane(cell - 1) && ownEdge(x0))
        shared.push_back({cell, cell * P, x0, cell * P - 1});
    }
    bgRow.resize(size_t(n) * 4);
    buf.resize(size_t(n) * 4);
    for (int i = 0; i < n; ++i) std::memcpy(&bgRow[size_t(i) * 4], &bg[size_t(i)], 4);
    for (long long p = top_; p < bottom_; ++p) {
      const long long yt = p - top.pos, yb = p - bot.pos;
      const FrameCopy* from = yt < seam ? &top : yb >= seam ? &bot : nullptr;
      const long long y = from == &top ? yt : yb;
      if (!from || y < 0 || y >= H) {
        canvas_.writeSpan(p, x0, x1, bgRow.data());
        continue;
      }
      std::memcpy(buf.data(), &from->px[(size_t(y) * W + size_t(x0)) * 4], size_t(n) * 4);
      // Not what the excluded rectangle covered in that frame.
      for (int c = x0 / P; c <= (x1 - 1) / P; ++c)
        if (from->excl[size_t(std::min(int(y) / BR, R - 1)) * C + size_t(c)]) {
          const int a = std::max(x0, c * P) - x0, b = std::min(x1, (c + 1) * P) - x0;
          std::memcpy(&buf[size_t(a) * 4], &bgRow[size_t(a) * 4], size_t(b - a) * 4);
        }
      canvas_.writeSpan(p, x0, x1, buf.data());
    }
  }
  // A cell that a pane shares with the page is held back with the pane in
  // every frame (the block beside what stays on the screen is not offered),
  // so no frame ever wrote the page's few pixels in it, and the plain fill
  // drew them in the colour of whatever lay above. They continue the page's
  // row beside them: its background, a band or a rule across it. Not where a
  // frame did write the cell.
  // Where the topmost or the bottommost frame shows the row itself (what is
  // above the page and the page on the first screen, the page and what is
  // under it on the last), the cell is drawn as that screen shows it.
  if (shared.empty() || fromFrames.empty()) return;
  const int words = store_->words;
  // Only a cell no frame wrote in nine rows of ten gets fallback smearing
  // from its neighbour; keep a shared cell that has verified sub-cell pixels
  // so real scrolling content inside [s.from, s.to) is still restored.
  std::erase_if(shared, [&](Shared& s) {
    long long wrote = 0;
    for (long long p = top_; p < bottom_; ++p)
      wrote += (fromFrames[size_t(p - top_) * size_t(words) + size_t(s.cell >> 6)] >> (s.cell & 63)) & 1ull;
    s.allowSmear = 10 * wrote <= bottom_ - top_;
    return !s.allowSmear && edgeStripFor(s.cell, false) == nullptr;
  });
  if (shared.empty()) return;
  // The rows of the screen the page moves through, first to last (pageRows_).
  int pageRow0 = 0, pageRow1 = R - 1;
  while (pageRow0 < R && !pageRows_[size_t(pageRow0)]) ++pageRow0;
  while (pageRow1 >= 0 && !pageRows_[size_t(pageRow1)]) --pageRow1;
  if (pageRow0 > pageRow1) return;
  const auto markedCell = [&](const std::vector<uint64_t>& bits, long long p, int c) {
    return (bits[size_t(p - top_) * size_t(words) + size_t(c >> 6)] >> (c & 63)) & 1ull;
  };
  std::vector<uint8_t> row(size_t(W) * 4), run;
  // The first whole cell beside the pane can be held back too. Look
  // for a flat margin through the next pixel, with more than one colour
  // down it. Only the shared cell is always kept beside a watched run.
  // Beyond it use the page's settled pixels if the copy is out of date.
  for (Shared& s : shared) {
    const int next = s.beside + (s.beside > s.from ? P : -P);
    if (next < 0 || next >= W || isPane(next / P)) continue;
    bool flat = true;
    for (const FrameCopy* copy : {&top, &bot}) {
      for (int y = (pageRow0 + 1) * BR; flat && y < pageRow1 * BR; ++y) {
        if (hid(*copy, s.from, y) || hid(*copy, s.beside, y) || hid(*copy, next, y)) continue;
        const long long p = copy->pos + y;
        if (p < top_ || p >= bottom_) continue;
        const int c = s.beside / P;
        const auto current = [&](int cell) { return copy->tag[size_t(y / BR) * C + cell] == copy->serial; };
        const bool savedCell = current(c), savedNext = current(next / P);
        const bool pageCell = !savedCell && markedCell(fromFrames, p, c);
        if (!savedNext && !markedCell(fromFrames, p, next / P)) continue;
        if ((!savedNext || pageCell) && !canvas_.readRow(p, row.data())) continue;
        const uint32_t colour = savedNext ? at(*copy, next, y) : px(&row[size_t(next) * 4]);
        for (int x = s.from; x < s.to; ++x)
          if (at(*copy, x, y) != colour) flat = false;
        if (savedCell || pageCell)
          for (int x = c * P; x < (c + 1) * P; ++x)
            if ((savedCell ? at(*copy, x, y) : px(&row[size_t(x) * 4])) != colour) flat = false;
        s.marginColours.insert(colour);
      }
    }
    if (!flat || s.marginColours.size() < 2) s.marginColours.clear();
  }
  for (long long p = top_; p < bottom_; ++p) {
    if (!store_->has(p)) continue;
    const long long yt = p - top.pos, yb = p - bot.pos;
    // Not in the page's first and last block rows of the screen: a bar's
    // first or last rows may share them with the page.
    const FrameCopy* screen = yt >= 0 && yt < pageRow1 * BR ? &top : yb >= (pageRow0 + 1) * BR && yb < H ? &bot : nullptr;
    bool read = false;
    for (const Shared& s : shared) {
      if (markedCell(fromFrames, p, s.cell)) continue;
      const int c = s.beside / P;
      const bool gap = !s.marginColours.empty() && markedCell(gaps, p, c) && !store_->hidden(p, c);
      const int y = screen == &top ? int(yt) : int(yb);
      const bool screenOk = screen && !hid(*screen, s.from, y);
      if (screenOk) {
        canvas_.writeSpan(p, s.from, s.to, &screen->px[(size_t(y) * W + size_t(s.from)) * 4]);
        if (!gap || hid(*screen, s.beside, y)) continue;
      }
      const uint8_t* saved = !screenOk ? edgePixelAt(s.cell, p) : nullptr;
      if (saved) {
        canvas_.writeSpan(p, s.from, s.to, saved + size_t(s.from - s.cell * P) * 4);
        if (!gap) continue;
      }
      if (!s.allowSmear && !gap) continue;
      if (!read && !canvas_.readRow(p, row.data())) break;
      read = true;
      int from = s.from, to = s.to, beside = s.beside;
      const bool haveShared = screenOk || saved != nullptr;
      // Continue only a known background, never the next cell's ink.
      // Where the shared cell came from a screen or saved strip, keep it as drawn.
      if (gap) {
        const int next = beside + (beside > from ? P : -P);
        const uint32_t colour = px(&row[size_t(next) * 4]);
        if (markedCell(fromFrames, p, next / P) && s.marginColours.contains(colour) &&
            (!screenOk || at(*screen, s.from, y) == colour) &&
            (!saved || px(saved + size_t(s.from - s.cell * P) * 4) == colour)) {
          from = haveShared ? c * P : std::min(from, c * P);
          to = haveShared ? (c + 1) * P : std::max(to, (c + 1) * P);
          beside = next;
        } else if (haveShared || !s.allowSmear) {
          continue;
        }
      } else if (haveShared || !s.allowSmear) {
        continue;
      }
      run.resize(size_t(to - from) * 4);
      for (int x = from; x < to; ++x) std::memcpy(&run[size_t(x - from) * 4], &row[size_t(beside) * 4], 4);
      canvas_.writeSpan(p, from, to, run.data());
    }
  }
}

// ------------------------------------------------------------------ finish


// The rows the last movement brought are in one placed frame only, and GTK
// draws a glow over a page's last lines there that is gone once the page
// stands (#3047). `f`, the screen at the end, takes their place if nothing new
// is over them: the eight rows next to them are as in the image, and every edge
// `f` shows in them was there before. A glow only makes edges fainter, so they
// have to be stronger in `f` on the whole, or it is `f` that has the glow. It
// hides the page in the screen's last eight rows, so those are not asked. What
// is new in a side margin is a scroll bar: its own columns are left alone. Rows
// a later glow came over are as `f` has them, but look animated to flushPending().
// All of this holds for the frame placed last only, and the tracker may have left
// `f` out for one that waited (SkipReason::HalfDrawn).
void ScrollTracker::clearVeil(const FrameView& f, const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area) {
  if (!newest_ || capped_ || f.width != width_ || f.height != height_) return;
  Signature seen;
  computeSignature(f, opts_.cellPx, bandLo_, opts_.cellTexture, opts_.bandTexture, seen);
  for (int y = 0; y < height_; ++y)
    if (!rowStays(seen, *newest_, y)) return;
  const size_t W = size_t(store_->words), C = size_t(cells_), cell = size_t(opts_.cellPx) * 4, stride = size_t(width_) * 4;
  const int BR = opts_.blockRows, line = opts_.cellTexture / 64;  // an edge the page draws, in one channel
  const auto has = [](const uint64_t* row, size_t c) { return (row[c >> 6] >> (c & 63) & 1ull) != 0; };
  const auto blockRow = [&](int y) { return size_t(std::min(y / BR, blockRowCount_ - 1)) * W; };
  const auto margin = [&](size_t c) { return int(c) < cellLo_ || int(c) >= cellHi_; };
  Pending* pend = !pending_.empty() && pending_.back().pos == lastPos_ ? &pending_.back() : nullptr;
  std::vector<int> slot(size_t(height_), -1);  // the rows of that frame that still wait
  for (size_t i = 0; pend && i < pend->rows.size(); ++i) slot[size_t(pend->rows[i])] = int(i);
  std::vector<uint64_t> cells(size_t(height_) * W);  // what the last placed frame gave
  std::vector<uint8_t> asked(size_t(height_), 0);    // those rows and the ones next to them
  for (int y = 0; y < height_; ++y) {
    uint64_t some = 0;
    for (size_t w = 0, i = size_t(y) * W; w < W; ++w, ++i)
      some |= cells[i] = ((slot[size_t(y)] < 0 ? 0 : pend->open[size_t(slot[size_t(y)]) * W + w]) | gave_[i]) & ~blocked[blockRow(y) + w];
    if (some) std::fill(&asked[size_t(std::max(0, y - BR))], &asked[size_t(std::min(height_ - 1, y + BR))] + 1, uint8_t(1));
  }
  std::vector<uint8_t> placed(stride), above(stride), aside(C, 0);  // aside: 1 left alone, 2 changed in a side margin
  std::vector<int> fresh(C, 0);  // per block, what only `f` has
  bool differs = false;
  long long gain = 0;  // how much stronger the edges are in `f`
  for (int y = 0; y < height_; ++y) {
    const long long p = lastPos_ + y;
    std::swap(placed, above);
    if (!store_->has(p) || p < allowLo_ || p >= allowHi_ || !canvas_.readRow(p, placed.data())) std::fill(placed.begin(), placed.end(), uint8_t(0));
    const uint64_t* mine = &cells[size_t(y) * W];
    const uint8_t* now = f.row(y);
    const bool hidden = y < BR || y >= height_ - BR;
    for (size_t c = 0; asked[size_t(y)] && c < C; ++c) {
      const size_t from = c * cell, to = std::min(stride, from + cell), s = size_t(std::max(0, slot[size_t(y)]));
      if (!has(mine, c)) {
        if (hidden || margin(c) || has(&blocked[blockRow(y)], c) || (!store_->level(p, int(c)) && !store_->plain(p, int(c)))) continue;
        for (size_t k = from; k < to; ++k)  // an eighth: at 175% a few pixels of the text are drawn otherwise each time
          if (const int far = std::abs(now[k] - placed[k]); k % 4 < 3 && far >= line) fresh[c] += far / 8;
        continue;
      }
      if (slot[size_t(y)] >= 0 && has(&pend->open[s * W], c)) std::memcpy(&placed[from], &pend->pixels[s * stride + from], to - from);
      const auto edge = [&](int is, int was) {
        if (hidden || std::abs(is) < line) return;
        if (!margin(c)) gain += std::abs(is) - std::abs(was);
        if (is * was <= 0) fresh[c] += std::abs(is);
      };
      const bool left = c > 0 && has(mine, c - 1), up = y > 0 && has(mine - W, c);
      for (size_t k = from; k < to; ++k) {
        if (k % 4 == 3) continue;
        if (left || k >= from + 4) edge(now[k] - now[k - 4], placed[k] - placed[k - 4]);
        if (up) edge(now[k] - f.row(y - 1)[k], placed[k] - above[k]);
        if (now[k] == placed[k]) continue;
        if (margin(c)) aside[c] |= 2;
        else differs = true;
      }
    }
    if ((y + 1) % BR && y + 1 < height_) continue;
    for (size_t c = 0; c < C; ++c) {
      if (fresh[c] > 3 * opts_.cellPx * line) {  // one across the block
        if (!margin(c)) return;
        aside[c] |= 1;
      }
      fresh[c] = 0;
    }
  }
  if (gain < 0) return;
  for (int y = 0; y < height_; ++y) {
    if (!asked[size_t(y)]) continue;
    const long long p = lastPos_ + y;
    const bool first = p < extentLo0_ || p >= extentHi0_;
    const size_t s = size_t(std::max(0, slot[size_t(y)]));
    uint64_t* mine = &cells[size_t(y) * W];
    uint64_t some = 0;
    for (size_t c = 0; c < C; ++c) {
      const uint64_t bit = 1ull << (c & 63);
      const size_t from = c * cell, bytes = std::min(cell, stride - from);
      if (differs ? aside[c] & 1 : aside[c]) {
        mine[c >> 6] &= ~bit;
        continue;
      }
      for (FrameCopy* copy : {&topCopy_, &bottomCopy_})  // finish() draws from these too
        if ((differs || has(mine, c)) && copy->pos == lastPos_ && copy->syncedAt == frameSerial_ && !copy->px.empty())
          std::memcpy(&copy->px[size_t(y) * stride + from], f.row(y) + from, bytes);
      if (!has(mine, c)) continue;
      if (slot[size_t(y)] >= 0 && has(&pend->open[s * W], c)) {
        uint8_t* was = &pend->pixels[s * stride + from];
        if (!first && (!has(&area[blockRow(y)], c) || !std::memcmp(was, f.row(y) + from, bytes))) mine[c >> 6] &= ~bit;  // left to flushPending()
        std::memcpy(was, f.row(y) + from, bytes);
        pend->cells[s * C + c] = newest_->cellRow(y)[c];
        uint64_t& plain = pend->plain[s * W + (c >> 6)];
        plain = newest_->cellTexRow(y)[c] ? plain & ~bit : plain | bit;
      }
      some |= mine[c >> 6] & bit;
    }
    if (some) writeCells(p, f.row(y), newest_->bandRow(y), newest_->bandTexRow(y), mine, 1, &blocked[blockRow(y)]);
  }
}

TrackTotals ScrollTracker::finish(const FrameView* screen) {
  if (finished_) return totals_;
  placeWaiting(waitingSince_);
  finished_ = true;
  totals_.top = top_;
  totals_.bottom = bottom_;
  if (!hasFrame_) return totals_;
  FrameView straight;
  if (screen && shift_ && screen->data && screen->width == width_ && screen->height == height_) {
    straight = straighten(*screen);
    screen = &straight;
  }
  const int C = cells_, R = blockRowCount_, P = opts_.cellPx, BR = opts_.blockRows;
  closeMask();
  std::vector<uint64_t> blocked, area;
  const bool waits = hasDyn_ && !pending_.empty() && pending_.back().pos == lastPos_;
  {
    // The last frame's cells seen once: as seen, unless pinned or held as a
    // screen-fixed thin rule from the last learned step.
    std::fill(stillNow_.begin(), stillNow_.end(), 0);
    blocked_ = closed_;
    for (size_t i = 0; i < blocked_.size() && i < weakHold_.size(); ++i) blocked_[i] |= weakHold_[i];
    blockedWords(blocked);
    std::vector<uint64_t> near;
    pageArea(area, &near);
    if (screen) clearVeil(*screen, blocked, area);
    flushPending(blocked, area, near, true);
  }
  // The newest frame against the image, before anything is drawn or filled in
  // below: also one taken as not moved, whose place is only assumed.
  if (newest_) totals_.mismatched += mismatches(imageFit(*newest_, lastPos_, nullptr, 0));
  // The cells a frame wrote, or that three frames or more voted one plain
  // colour for where the screen showed the page, before anything is drawn or
  // filled in below (drawStaticColumns). A vote one or two frames gave may be
  // of a bar's row the page's row was passing, and one from outside the page's
  // area was drawn flat in the cell's commonest colour, the pane's.
  std::vector<uint64_t> fromFrames;
  if (!staticOff_ && (!watchCols_.empty() || !dynamicEdges_.empty()) && int(watchCols_.size()) != C) {
    const int words = store_->words;
    store_->ensure(top_, bottom_);
    fromFrames.assign(size_t(bottom_ - top_) * size_t(words), 0);
    for (long long p = top_; p < bottom_; ++p) {
      uint64_t* out = &fromFrames[size_t(p - top_) * size_t(words)];
      const size_t at = size_t(p - store_->origin) * size_t(words);
      for (int w = 0; w < words; ++w) out[w] = store_->prov[at + size_t(w)];
      for (int c = 0; c < C; ++c)
        if (store_->lead(p, c) >= 3 && store_->leadFromArea(p, c)) out[c >> 6] |= 1ull << (c & 63);
    }
  }
  // The pinned parts: connected regions of the closed mask, and where parts
  // that came loose were pinned (drawn once like the rest).
  std::vector<uint8_t> drawMask = closed_;
  for (size_t i = 0; i < drawMask.size() && i < released_.size(); ++i) drawMask[i] |= released_[i];
  std::vector<int> label(size_t(R) * C, -1);
  struct Part {
    int r0 = 1 << 30, r1 = -1, c0 = 1 << 30, c1 = -1;
    long long blocks = 0;
    bool splitOff = false;  // split from the part it touched, where the width jumps
    int pieceOf = -1;       // a piece of the split-off part this is close under
  };
  std::vector<Part> parts;
  std::vector<int> stack;
  for (int i = 0; i < R * C; ++i) {
    if (!drawMask[size_t(i)] || label[size_t(i)] >= 0) continue;
    const int id = int(parts.size());
    parts.push_back({});
    label[size_t(i)] = id;
    stack.push_back(i);
    while (!stack.empty()) {
      const int j = stack.back();
      stack.pop_back();
      const int r = j / C, c = j % C;
      Part& part = parts.back();
      part.r0 = std::min(part.r0, r);
      part.r1 = std::max(part.r1, r);
      part.c0 = std::min(part.c0, c);
      part.c1 = std::max(part.c1, c);
      ++part.blocks;
      const int nb[4][2] = {{r - 1, c}, {r + 1, c}, {r, c - 1}, {r, c + 1}};
      for (const auto& q : nb) {
        if (q[0] < 0 || q[0] >= R || q[1] < 0 || q[1] >= C) continue;
        const int k = q[0] * C + q[1];
        if (drawMask[size_t(k)] && label[size_t(k)] < 0) {
          label[size_t(k)] = id;
          stack.push_back(k);
        }
      }
    }
  }
  totals_.pinnedRegions = int(parts.size());
  // A part whose width jumps from one block row to the next is two things
  // that touch: a cookie box over the bottom of a side bar's column sticks
  // out of the side bar (Stack Overflow, 18 blocks wide to 53). From the row
  // where the width doubles or halves, by at least 16 blocks, the rows are a
  // part of their own (a list's items of other lengths are not).
  {
    const size_t n = parts.size();
    for (size_t i = 0; i < n; ++i) {
      int id = int(i), prevW = -1;
      for (int r = parts[i].r0; r <= parts[i].r1; ++r) {
        int a = C, b = -1;
        for (int c = parts[i].c0; c <= parts[i].c1; ++c)
          if (label[size_t(r) * C + c] == int(i)) {
            a = std::min(a, c);
            b = std::max(b, c);
          }
        if (b < 0) {
          prevW = -1;
          continue;
        }
        const int w = b - a + 1;
        const int wide = std::max(w, prevW), narrow = std::min(w, prevW);
        if (prevW > 0 && wide >= 2 * narrow && wide - narrow >= 16) {
          id = int(parts.size());
          parts.push_back({});
          parts.back().splitOff = true;
        }
        prevW = w;
        if (id == int(i)) continue;
        for (int c = a; c <= b; ++c)
          if (label[size_t(r) * C + c] == int(i)) label[size_t(r) * C + c] = id;
      }
    }
    if (parts.size() > n) {
      for (Part& part : parts) {
        const bool splitOff = part.splitOff;
        part = Part{};
        part.splitOff = splitOff;
      }
      for (int i = 0; i < R * C; ++i) {
        const int l = label[size_t(i)];
        if (l < 0) continue;
        Part& part = parts[size_t(l)];
        part.r0 = std::min(part.r0, i / C);
        part.r1 = std::max(part.r1, i / C);
        part.c0 = std::min(part.c0, i % C);
        part.c1 = std::max(part.c1, i % C);
        ++part.blocks;
      }
    }
  }
  // The screen's first and last block rows the page moved through (pageRows_,
  // as known now). Under the last one the first screen shows what is under
  // the page (an input bar, the window's edge), and above the first one the
  // last screen shows what is over it.
  int pageRow0 = 0, pageRow1 = R - 1;
  while (pageRow0 < R && !pageRows_[size_t(pageRow0)]) ++pageRow0;
  while (pageRow1 >= 0 && !pageRows_[size_t(pageRow1)]) --pageRow1;
  // An input field can line up with a short topic above the messages.
  // Only separate parts below the moving page in its own columns. A header
  // can still belong to a sidebar that extends down beside the page.
  std::vector<uint8_t> pageCol(static_cast<size_t>(C), 0);
  for (int i = 0; i < R * C; ++i)
    if (pageMoved_[size_t(i)]) pageCol[size_t(i % C)] = 1;
  std::vector<uint8_t> footer(parts.size());
  if (pageRow0 <= pageRow1 && pageRow1 < R - 1)
    for (size_t i = 0; i < parts.size(); ++i) {
      const Part& part = parts[i];
      // Allow one block for the widened mask above the shared edge.
      if (part.r0 < pageRow1 - 1 || part.r1 < pageRow1) continue;
      for (int c = part.c0; c <= part.c1; ++c)
        // A change of width can split the field from its upper edge.
        // Count that edge only where it touches the mask below the page.
        if (pageCol[size_t(c)] && (part.r1 > pageRow1 || label[size_t(pageRow1 + 1) * C + c] >= 0)) {
          footer[i] = 1;
          break;
        }
    }
  // Parts that share columns and are close one above the other are one
  // pinned thing (the items of a side bar's list, with flat rows between
  // them): a group, anchored by its top edge. What starts in the top half of
  // the screen is pinned at the top and is in the image once, as the topmost
  // frame shows it; what starts lower (a floating box, a cookie bar) is
  // pinned at the bottom, as the bottommost frame shows it.
  std::vector<int> group(parts.size());
  std::iota(group.begin(), group.end(), 0);
  const auto find = [&](int i) {
    while (group[size_t(i)] != i) i = group[size_t(i)] = group[size_t(group[size_t(i)])];
    return i;
  };
  // The pieces of a thing split off in the lower half: parts close under it
  // and within its columns (a cookie banner's line of text and its buttons,
  // under its plain top), however narrow, are kept apart with it too.
  {
    std::vector<size_t> order(parts.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return parts[a].r0 < parts[b].r0; });
    for (size_t j : order) {
      Part& piece = parts[j];
      if (piece.splitOff || piece.r0 * BR * 2 < height_) continue;
      for (size_t i : order) {
        const Part& above = parts[i];
        if (i == j || !above.splitOff || above.r0 >= piece.r0 || above.r0 * BR * 2 < height_) continue;
        if (piece.c0 >= above.c0 && piece.c1 <= above.c1 && piece.r0 - above.r1 - 1 <= R / 4) {
          piece.pieceOf = int(i);
          break;
        }
      }
    }
  }
  for (size_t a = 0; a < parts.size(); ++a)
    for (size_t b = a + 1; b < parts.size(); ++b) {
      const Part& A = parts[a];
      const Part& Bp = parts[b];
      const int overlap = std::min(A.c1, Bp.c1) - std::max(A.c0, Bp.c0) + 1;
      const int narrower = std::min(A.c1 - A.c0, Bp.c1 - Bp.c0) + 1;
      const int gap = std::max(A.r0, Bp.r0) - std::min(A.r1, Bp.r1) - 1;
      // A part split off where the width jumped, that starts in the lower
      // half, is a thing of its own, not the next item of what is above it
      // (the cookie box under a side bar, an advertisement bar under a
      // column); items of one list, wide and narrow, are separate parts and
      // keep together.
      const Part& upper = A.r0 <= Bp.r0 ? A : Bp;
      const Part& lower = &upper == &A ? Bp : A;
      const int wu = upper.c1 - upper.c0 + 1, wl = lower.c1 - lower.c0 + 1;
      // So is one much wider than the part above it (a cookie banner under a
      // column of advertisements that sticks): twice as wide and 16 blocks.
      const bool apart =
          lower.r0 * BR * 2 >= height_ &&
          (lower.splitOff || wl >= 2 * wu + 16 || (lower.pieceOf >= 0 && upper.r0 < parts[size_t(lower.pieceOf)].r0));
      // Items of a side bar's list are one thing however far apart (the
      // items between them may not have been learned): narrow parts, under a
      // third of the width, with their left or right edges aligned.
      const bool list = std::max(wu, wl) * 3 < C && (std::abs(A.c0 - Bp.c0) <= 2 || std::abs(A.c1 - Bp.c1) <= 2);
      if (footer[a] == footer[b] && overlap * 2 >= narrower && (gap <= R / 4 || list) && !apart)
        group[size_t(find(int(a)))] = find(int(b));
    }
  std::vector<int> groupTop(parts.size(), R);
  for (size_t i = 0; i < parts.size(); ++i) groupTop[size_t(find(int(i)))] = std::min(groupTop[size_t(find(int(i)))], parts[i].r0);
  std::vector<uint8_t> topAnchored(parts.size());
  for (size_t i = 0; i < parts.size(); ++i) topAnchored[i] = !footer[i] && groupTop[size_t(find(int(i)))] * BR * 2 < height_;
  // A pinned thing is in the image as a rectangle: its group's bounding
  // box of blocks, so that the ragged edge of a side bar's list (an item's
  // text a block longer than the mask) comes with it. Inside the screen that
  // shows it once, the rest of the box is what that screen showed there.
  std::vector<int> boxOf(size_t(R) * C, -1);
  {
    std::vector<Part> box(parts.size());
    for (size_t i = 0; i < parts.size(); ++i) {
      Part& b = box[size_t(find(int(i)))];
      b.r0 = std::min(b.r0, parts[i].r0);
      b.r1 = std::max(b.r1, parts[i].r1);
      b.c0 = std::min(b.c0, parts[i].c0);
      b.c1 = std::max(b.c1, parts[i].c1);
    }
    for (size_t i = 0; i < parts.size(); ++i)
      for (int r = parts[i].r0; r <= parts[i].r1; ++r)
        for (int c = parts[i].c0; c <= parts[i].c1; ++c)
          if (label[size_t(r) * C + c] == int(i)) boxOf[size_t(r) * C + c] = find(int(i));
    // Widened by a block, as the mask is: the last item's descenders.
    std::vector<uint8_t> noCrossFromLeft, noCrossFromRight;
    paneNoCross(noCrossFromLeft, noCrossFromRight);
    for (size_t g = 0; g < box.size(); ++g)
      if (find(int(g)) == int(g)) {
        const int cLo = std::max(0, box[g].c0 - (box[g].c0 > 0 && noCrossFromRight[size_t(box[g].c0 - 1)] ? 0 : 1));
        const int cHi = std::min(C - 1, box[g].c1 + (box[g].c1 + 1 < C && noCrossFromLeft[size_t(box[g].c1 + 1)] ? 0 : 1));
        for (int r = std::max(0, box[g].r0 - 1); r <= std::min(R - 1, box[g].r1 + 1); ++r)
          for (int c = cLo; c <= cHi; ++c)
            if (boxOf[size_t(r) * C + c] < 0) boxOf[size_t(r) * C + c] = int(g);
      }
  }
  // Where the first or the last screen shows each pinned thing (#1538): a
  // column that sticks lies lower on the first screen than where it stuck
  // (the page lays it out there), and is drawn from there, whole. Its picture
  // is what its blocks showed while pinned (and the pictures of parts that
  // came loose); where the screen shows it at its pinned place, or nowhere
  // else for sure, it is drawn at its pinned place.
  // A copy's cells (as the signature counts them), where it holds them; -1 elsewhere.
  const auto cellsOf = [&](const FrameCopy& copy) {
    std::vector<int> out(size_t(height_) * C, -1);
    if (copy.tag.empty()) return out;
    for (int y = 0; y < height_; ++y)
      for (int c = 0; c < C; ++c) {
        if (copy.tag[size_t(std::min(y / BR, R - 1)) * C + c] != copy.serial) continue;
        const int x0 = c * P, x1 = std::min(width_, x0 + P);
        unsigned sum = 0;
        for (int x = x0; x < x1; ++x) {
          const uint8_t* q = &copy.px[(size_t(y) * width_ + x) * 4];
          sum += unsigned(q[0]) + 2u * q[1] + q[2];
        }
        out[size_t(y) * C + c] = int(sum * 16u / unsigned(x1 - x0));
      }
    return out;
  };
  std::vector<int> topCells, bottomCells;
  std::vector<int> shiftOf(parts.size(), 0);
  {
    std::vector<std::vector<int>> ys(parts.size()), cs(parts.size());
    std::vector<std::vector<uint16_t>> vs(parts.size());
    const auto add = [&](int y, int c, uint16_t v) {
      if (y < 0 || y >= height_ || c < 0 || c >= C) return;
      const int l = label[size_t(std::min(y / BR, R - 1)) * C + c];
      if (l < 0) return;
      const size_t g = size_t(find(l));
      ys[g].push_back(y);
      cs[g].push_back(c);
      vs[g].push_back(v);
    };
    for (int i = 0; i < R * C; ++i) {
      if (!pinned_[size_t(i)] || !picAt_[size_t(i)]) continue;
      const int br = i / C, c = i % C;
      for (int y = br * BR; y < std::min(height_, (br + 1) * BR); ++y)
        if (pinTex_[size_t(y) * C + c]) add(y, c, pinPic_[size_t(y) * C + c]);
    }
    for (const Loose& part : releasedPics_)
      for (size_t k = 0; k < part.values.size(); ++k) add(part.ys[k], part.cs[k], part.values[k]);
    const unsigned tol = unsigned(opts_.cellTolerance);
    for (size_t g = 0; g < parts.size(); ++g) {
      if (find(int(g)) != int(g) || int(vs[g].size()) < kLooseCells) continue;
      const bool topSide = topAnchored[g];
      std::vector<int>& cells = topSide ? topCells : bottomCells;
      if (cells.empty()) cells = cellsOf(topSide ? topCopy_ : bottomCopy_);
      // Rows counted once each (the samples go cell by cell).
      std::vector<int> rowStamp(size_t(height_), 0);
      int stamp = 0;
      const auto shareAt = [&](int s, int* compared, int* rows) {
        int agree = 0, seen = 0;
        *rows = 0;
        ++stamp;
        for (size_t k = 0; k < vs[g].size(); ++k) {
          const int y = ys[g][k] + s;
          if (y < 0 || y >= height_) continue;
          const int v = cells[size_t(y) * C + cs[g][k]];
          if (v < 0) continue;
          ++seen;
          agree += absDiff(unsigned(v), vs[g][k]) <= tol;
          if (rowStamp[size_t(y)] != stamp) {
            rowStamp[size_t(y)] = stamp;
            ++*rows;
          }
        }
        *compared = seen;
        return seen ? double(agree) / seen : 0.0;
      };
      int compared = 0, rows = 0;
      if (shareAt(0, &compared, &rows) >= kInPlace && compared >= kLooseCells) continue;
      double best = 0;
      for (int s = -height_ + 1; s < height_; ++s) {
        const double share = shareAt(s, &compared, &rows);
        if (share < kLooseShare || share <= best || compared < kLooseCells || rows < opts_.minEvidenceRows) continue;
        best = share;
        shiftOf[g] = s;
      }
    }
  }
  // Per block of the first and the last screen, the pinned group drawn there.
  std::vector<int> drawnTop(size_t(R) * C, -1), drawnBottom(size_t(R) * C, -1);
  auto overlay = [&](const FrameCopy& copy, bool topSide) {
    const long long pos = copy.pos;
    std::vector<int>& drawn = topSide ? drawnTop : drawnBottom;
    for (int r = 0; r < R; ++r)
      for (int k = 0; k < BR && r * BR + k < height_; ++k)
        for (int c = 0; c < C;) {
          const int g = boxOf[size_t(r) * C + c];
          if (g < 0 || bool(topAnchored[size_t(g)]) != topSide) {
            ++c;
            continue;
          }
          // The copy's row that shows this row of the thing.
          const int y = r * BR + k + shiftOf[size_t(g)];
          // A box's cells that are none of its group's parts are not taken
          // from beyond the page, where the screen shows what is pinned at
          // the other end: the first screen's input bar is at the image's
          // end, not under the first screen (#2458). Nor from the page's own
          // first or last block row, which such a bar shares with it.
          const int yr = std::min(std::max(y, 0) / BR, R - 1);
          const bool beyond =
              pageRow0 <= pageRow1 && (topSide ? pageRow1 < R - 1 && yr >= pageRow1 : pageRow0 > 0 && yr <= pageRow0);
          const auto take = [&](int cc) {
            if (boxOf[size_t(r) * C + cc] != g || y < 0 || y >= height_ || copy.tag[size_t(yr) * C + cc] != copy.serial)
              return false;
            const int l = label[size_t(r) * C + cc];
            return !beyond || (l >= 0 && find(l) == g);
          };
          if (!take(c)) {
            ++c;
            continue;
          }
          int e = c;
          while (e < C && take(e)) drawn[size_t(std::min(y / BR, R - 1)) * C + e++] = g;
          const long long p = pos + y;
          if (p >= top_ && p < bottom_) {
            const int x0 = c * P, x1 = std::min(width_, e * P);
            canvas_.writeSpan(p, x0, x1, &copy.px[(size_t(y) * width_ + x0) * 4]);
            for (int q = c; q < e; ++q) store_->set(p, q, 1);
          }
          c = e;
        }
  };
  overlay(topCopy_, true);
  overlay(bottomCopy_, false);
  // What no frame showed clear: within the first or the last screen as that
  // screen showed it (a header's edge that changed when it began to cast a
  // shadow); elsewhere a plain colour, the background of the pinned part in
  // that column (a side bar as tall as the screen), else the most common
  // colour of the first screen.
  // A pinned thing's own plain colour as the screen shows it, joined to it
  // (#1538): an advertisement's plain colour below its artwork, a banner's
  // sides. They are its, not the page's: drawn from the screen it is drawn
  // from, never from the other.
  const auto ownersIn = [&](const FrameCopy& copy, std::vector<int>& cells, bool topSide) {
    const unsigned tol = unsigned(opts_.cellTolerance);
    std::vector<int> owner = label;
    if (cells.empty()) cells = cellsOf(copy);
    const int strict = int(tol / 8);
    // A block's one colour down its rows in the copy, or -1.
    const auto even = [&](int i) {
      const int br = i / C, c = i % C;
      int colour = -1;
      for (int y = br * BR; y < std::min(height_, (br + 1) * BR); ++y) {
        const int v = cells[size_t(y) * C + c];
        if (v < 0 || (colour >= 0 && std::abs(v - colour) > strict)) return -1;
        if (colour < 0) colour = v;
      }
      return colour;
    };
    std::vector<std::array<int, 256>> counts(parts.size());
    for (auto& k : counts) k.fill(0);
    for (int i = 0; i < R * C; ++i)
      if (label[size_t(i)] >= 0) {
        const int v = even(i);
        if (v >= 0) ++counts[size_t(find(label[size_t(i)]))][size_t(std::min(255, v / 64))];
      }
    // Its background: the commonest plain cell of its picture (what its
    // pinned blocks showed in place), else of what the copy shows of it.
    std::vector<std::array<int, 256>> plain(parts.size());
    for (auto& k : plain) k.fill(0);
    for (int i = 0; i < R * C; ++i) {
      if (label[size_t(i)] < 0 || !pinned_[size_t(i)] || !picAt_[size_t(i)]) continue;
      const int br = i / C, c = i % C;
      for (int y = br * BR; y < std::min(height_, (br + 1) * BR); ++y)
        if (!pinTex_[size_t(y) * C + c]) ++plain[size_t(find(label[size_t(i)]))][size_t(std::min(255, pinPic_[size_t(y) * C + c] / 64))];
    }
    std::vector<int> bgOf(parts.size(), -1);
    for (size_t g = 0; g < parts.size(); ++g) {
      for (const auto* k : {&plain[g], &counts[g]}) {
        int best = 0;
        for (int b = 0; b < 256; ++b)
          if ((*k)[size_t(b)] > best) {
            best = (*k)[size_t(b)];
            bgOf[g] = b * 64 + 32;
          }
        if (best > 0) break;
      }
      const unsigned endCell = (!topSide && copy.bgSwitched) ? copy.bgCell : pageCell_;
      if (bgOf[g] >= 0 && absDiff(uint16_t(bgOf[g]), endCell) <= tol) bgOf[g] = -1;
    }
    // And the block around each part (its edge, as the closed mask has it).
    std::vector<uint8_t> noCrossFromLeft, noCrossFromRight;
    paneNoCross(noCrossFromLeft, noCrossFromRight);
    for (int i = 0; i < R * C; ++i) {
      if (label[size_t(i)] < 0) continue;
      const int r = i / C, c = i % C;
      for (int rr = std::max(0, r - 1); rr <= std::min(R - 1, r + 1); ++rr)
        for (int cc = std::max(0, c - 1); cc <= std::min(C - 1, c + 1); ++cc) {
          if (cc > c && noCrossFromLeft[size_t(cc)]) continue;
          if (cc < c && noCrossFromRight[size_t(cc)]) continue;
          if (owner[size_t(rr) * C + cc] < 0) owner[size_t(rr) * C + cc] = find(label[size_t(i)]);
        }
    }
    // The topic bar can have the same background as the input field.
    const auto canOwn = [&](int g, int r) { return !footer[size_t(g)] || r >= pageRow1 - 1; };
    std::vector<int> stack;
    for (int i = 0; i < R * C; ++i)
      if (owner[size_t(i)] >= 0) stack.push_back(i);
    while (!stack.empty()) {
      const int i = stack.back();
      stack.pop_back();
      const int g = find(owner[size_t(i)]);
      if (bgOf[size_t(g)] < 0) continue;
      const int r = i / C, c = i % C;
      const int nb[4] = {r > 0 ? i - C : -1, r + 1 < R ? i + C : -1, c > 0 ? i - 1 : -1, c + 1 < C ? i + 1 : -1};
      for (int k : nb) {
        if (k < 0 || owner[size_t(k)] >= 0 || !canOwn(g, k / C)) continue;
        const int v = even(k);
        if (v < 0 || absDiff(uint16_t(v), uint16_t(bgOf[size_t(g)])) > tol) continue;
        owner[size_t(k)] = g;
        stack.push_back(k);
      }
    }
    // A block of a part's own background that the copy shows apart from it
    // (the rows between hold no copy: an advertisement's artwork above the
    // last screen's lower half): its too.
    for (int i = 0; i < R * C; ++i) {
      if (owner[size_t(i)] >= 0) continue;
      const int v = even(i);
      if (v < 0) continue;
      for (size_t g = 0; g < parts.size(); ++g)
        if (find(int(g)) == int(g) && bgOf[g] >= 0 && canOwn(int(g), i / C) && absDiff(uint16_t(v), uint16_t(bgOf[g])) <= unsigned(strict)) {
          owner[size_t(i)] = int(g);
          break;
        }
    }
    return owner;
  };
  // The rows of the screen the page never moved through (pageRows_, as known
  // now): above its first row in the topmost frame, under its last in the
  // bottommost. What those two screens show there is the image's two ends (a
  // title bar, an input bar, the window's edge), wherever the copy holds it:
  // kept whole (the first screen), as a row beyond the page (keepCopy), or as
  // a block held back. Those rows were left to the plain fill, which drew the
  // bar above them on. (pageRow0 and pageRow1, above.)
  // Not a part of the page that changes in place (a video at the page's top
  // is never proved to move either): it is in the image from one frame, and
  // a second frame's pixels beside them would show two pictures of it.
  std::vector<int> bandOfCell(static_cast<size_t>(C), 0);
  {
    const int B = int(bandLo_.size()) - 1;
    for (int k = 0; k < B; ++k)
      for (int c = k == 0 ? 0 : bandLo_[size_t(k)]; c < (k == B - 1 ? C : bandLo_[size_t(k) + 1]); ++c) bandOfCell[size_t(c)] = k;
  }
  for (const FrameCopy* copy : {&topCopy_, &bottomCopy_}) {
    const bool topSide = copy == &topCopy_;
    const std::vector<int> owner = ownersIn(*copy, topSide ? topCells : bottomCells, topSide);
    const bool haveBeyond = pageRow0 <= pageRow1 && copy->beyond.size() == size_t(R) * C;
    const auto isBottomBarBorder = [&](int rr, int cc) {
      int minC = C, maxC = -1;
      for (size_t g = 0; g < parts.size(); ++g)
        if (!topAnchored[size_t(find(int(g)))] && rr >= parts[g].r0 - 4 && rr <= parts[g].r1) {
          minC = std::min(minC, parts[g].c0);
          maxC = std::max(maxC, parts[g].c1);
        }
      return maxC >= minC && cc >= minC && cc <= maxC;
    };
    for (int y = 0; y < height_; ++y) {
      const long long p = copy->pos + y;
      if (p < top_ || p >= bottom_) continue;
      const int r = std::min(y / BR, R - 1);
      // (With the page's own first or last block row where such rows lie
      // beyond it, as keepCopy keeps them: its cells the page's rows did not
      // settle are a bar's.)
      const bool beyondRow = haveBeyond && (topSide ? r < pageRow0 + (pageRow0 > 0 ? 1 : 0) : r > pageRow1 - (pageRow1 < R - 1 ? 1 : 0));
      for (int c = 0; c < C;) {
        // Never under a part pinned at the other end: a side bar is at the top
        // once, and an advertisement's plain colour below its artwork (shown
        // only once the page had moved) is not drawn at the image's end.
        // Not a plain cell three frames or more agreed on: one screen's copy
        // does not outweigh them (the first screen's cookie banner or a notice
        // dismissed after it, over a margin the page showed in the frames
        // after it). One or two may have been a header not learned yet over a
        // heading only that screen showed clear.
        auto hole = [&](int cc) {
          const int l = owner[size_t(r) * C + cc];
          const bool held = copy->tag[size_t(r) * C + cc] == copy->serial ||
                            (beyondRow && copy->beyond[size_t(r) * C + cc] == copy->serial &&
                             !(hasDyn_ && store_->isDyn(p, bandOfCell[size_t(cc)])));
          const bool dropWeak = !topSide && weakHold_[size_t(r) * C + cc] && !isBottomBarBorder(r, cc);
          if (!held || dropWeak || (l >= 0 && bool(topAnchored[size_t(l)]) != topSide) ||
              store_->lead(p, cc) >= 3)
            return false;
          const int level = store_->level(p, cc);
          if (level == 0) return true;
          // A slow step can leave a single sighting of a bar's edge over
          // the page. The first step can carry the header's edge into
          // the next block before the page is seen there again.
          const bool atEdge = topSide ? pageRow0 > 0 && pageRow0 <= pageRow1 && r >= pageRow0 && r <= pageRow0 + 1
                                      : beyondRow && r == pageRow1;
          if (level != 1 || !atEdge ||
              (topSide ? drawnTop : drawnBottom)[size_t(r) * C + cc] >= 0 ||
              (hasDyn_ && store_->isDyn(p, bandOfCell[size_t(cc)]))) return false;
          if (!topSide) return pageCol[size_t(cc)] != 0;
          // Above the page a header may have disappeared. Only restore
          // the page's own flat background from the topmost screen.
          for (int x = cc * P; x < std::min(width_, (cc + 1) * P); ++x)
            if (px(&copy->px[(size_t(y) * width_ + x) * 4]) != pageColour_) return false;
          return true;
        };
        if (!hole(c)) {
          ++c;
          continue;
        }
        int e = c;
        while (e < C && hole(e)) store_->set(p, e++, 1);
        const int x0 = c * P, x1 = std::min(width_, e * P);
        canvas_.writeSpan(p, x0, x1, &copy->px[(size_t(y) * width_ + x0) * 4]);
        c = e;
      }
    }
  }
  if (waits) fillDynamic(spare_.back(), blocked, area);
  // Cells one frame showed where nothing proved the page (flushPending), but
  // not where something is known to stay on the screen.
  for (const SeenOnce& s : seenOnce_) {
    const uint8_t* closed = &closed_[size_t(std::min(s.y / BR, R - 1)) * size_t(C)];
    uint64_t* once = &store_->once[size_t(s.pos - store_->origin) * size_t(store_->words)];
    const bool inside = s.pos >= top_ && s.pos < bottom_;
    for (int c = s.c; c < s.e; ++c) {
      if (inside && store_->level(s.pos, c) == 0 && !store_->plain(s.pos, c) && !closed[c] &&
          !(hasDyn_ && store_->isDyn(s.pos, bandOfCell[size_t(c)])))
        store_->set(s.pos, c, 1);
      else
        once[c >> 6] &= ~(1ull << (c & 63));
    }
  }
  // Snapshot cells still unwritten before plain votes and hole fills mark them
  // written, so finish() can tell whether a switched-background stretch ended
  // up filled with a contrasting colour (#3719, #3657).
  store_->ensure(top_, bottom_);
  std::vector<uint64_t> unwritten;
  if (totals_.mismatched == 0 && bottom_ - top_ > height_) {
    const size_t words = size_t(bottom_ - top_) * size_t(store_->words);
    const size_t start = size_t(top_ - store_->origin) * size_t(store_->words);
    unwritten.resize(words);
    for (size_t i = 0; i < words; ++i) unwritten[i] = ~store_->prov[start + i];
  }
  // Plain cells nothing better was written for: the colour most frames
  // showed there (flushPending), its pixels already in the image.
  for (long long p = top_; p < bottom_; ++p)
    for (int c = 0; c < C; ++c)
      if (store_->level(p, c) == 0 && store_->plain(p, c)) store_->set(p, c, 1);
  // What no frame showed clear: a plain colour, in each column the most
  // common colour of the cell over up to 16 written rows above it (below,
  // where there are none). Under a pinned group a third of the screen tall
  // in that column (a side bar), the group's own background instead: the
  // most common colour of the cell over all the rows the first or the last
  // screen drew it in, never a box's colour or its last item's. Nothing is
  // filled in from cells seen once: a line's highlight would run on below it.
  const uint32_t page = pageColour_;
  for (long long p = top_; p < bottom_; ++p) {
    // A row no placed frame covered (none can be since a placement on the
    // hint must overlap the image; kept so that such a row is never plain
    // without saying so): every cell of it.
    if (!store_->shown[size_t(p - store_->origin)]) {
      totals_.hiddenCells += C;
      ++totals_.hiddenRows;
      continue;
    }
    bool any = false;
    for (int c = 0; c < C; ++c)
      if (store_->level(p, c) == 0 && store_->hidden(p, c)) {
        ++totals_.hiddenCells;
        any = true;
      }
    totals_.hiddenRows += any;
  }
  // The pinned group the first or the last screen drew at page cell (p, c),
  // and which of the two copies drew it; -1 for the page.
  const auto ownerOf = [&](long long p, int c, const FrameCopy** by) {
    for (const FrameCopy* copy : {&topCopy_, &bottomCopy_}) {
      const long long y = p - copy->pos;
      if (y < 0 || y >= height_) continue;
      const int g = (copy == &topCopy_ ? drawnTop : drawnBottom)[size_t(std::min(int(y) / BR, R - 1)) * C + c];
      if (g < 0) continue;
      if (by) *by = copy;
      return g;
    }
    return -1;
  };
  std::vector<uint8_t> fill(size_t(width_) * 4);
  std::vector<uint32_t> colour(size_t(C), page);
  std::vector<uint8_t> known(size_t(C), 0);
  std::map<long long, std::vector<uint8_t>> rows;  // rows read back, a few at a time
  const auto rowAt = [&](long long p) -> const std::vector<uint8_t>* {
    auto it = rows.find(p);
    if (it == rows.end()) {
      if (rows.size() > 64) rows.clear();
      std::vector<uint8_t> buf(size_t(width_) * 4);
      if (!canvas_.readRow(p, buf.data())) return nullptr;
      it = rows.emplace(p, std::move(buf)).first;
    }
    return &it->second;
  };
  std::vector<int> colWandBlocks(size_t(C), 0);
  for (int i = 0; i < R * C; ++i)
    if (everWandering_[size_t(i)]) ++colWandBlocks[size_t(i % C)];
  std::vector<uint8_t> changingCol(size_t(C), 0);
  // Require >= 4 wandering blocks in a column so a tall changing side advert
  // or slideshow is caught without catching a brief hover blink (#3658).
  for (int c = 0; c < C; ++c) {
    if (colWandBlocks[size_t(c)] >= 4)
      for (int k = std::max(0, c - 2); k < std::min(C, c + 3); ++k) changingCol[size_t(k)] = 1;
  }
  // A changing side part can miss wandering votes in a single 8 px column or
  // narrow interior band by chance; mark the contiguous non-full-width pinned
  // span when at least a quarter of its columns hold >= 4 wandering blocks,
  // and bridge narrow gaps (<= 8 cells = 64 px) inside the same changing part.
  for (int r = 0; r < R; ++r) {
    auto held = [&](int c) {
      const size_t bi = size_t(r) * C + size_t(c);
      return pinned_[bi] != 0 || closed_[bi] != 0 || label[bi] >= 0 || drawnTop[bi] >= 0 || drawnBottom[bi] >= 0;
    };
    int heldC = 0;
    for (int c = 0; c < C; ++c) heldC += held(c);
    if (heldC * 3 >= 2 * C) continue;
    for (int c = 0; c < C;) {
      if (!held(c)) {
        ++c;
        continue;
      }
      int e = c, tallWand = 0;
      while (e < C && held(e)) {
        tallWand += colWandBlocks[size_t(e)] >= 4;
        ++e;
      }
      if (tallWand >= 2 && tallWand * 4 >= (e - c))
        for (int k = std::max(0, c - 1); k < std::min(C, e + 1); ++k) changingCol[size_t(k)] = 1;
      c = e;
    }
  }
  for (int c = 0; c < C;) {
    if (changingCol[size_t(c)]) {
      ++c;
      continue;
    }
    int e = c;
    while (e < C && !changingCol[size_t(e)]) ++e;
    if (c > 0 && e < C && e - c <= 8)
      for (int k = c; k < e; ++k) changingCol[size_t(k)] = 1;
    c = e;
  }
  std::vector<int> groupTotalB(parts.size(), 0), groupWandB(parts.size(), 0);
  for (int i = 0; i < R * C; ++i) {
    if (label[size_t(i)] < 0) continue;
    const int g = find(label[size_t(i)]);
    ++groupTotalB[size_t(g)];
    groupWandB[size_t(g)] += everWandering_[size_t(i)] != 0;
  }
  std::vector<int8_t> groupUnif(parts.size(), -1);
  const auto isUniformSidebarGroup = [&](int g, const FrameCopy* by) -> bool {
    if (g < 0 || size_t(g) >= parts.size() || !by || by->px.size() < size_t(height_) * size_t(width_) * 4) return false;
    int8_t& cached = groupUnif[size_t(g)];
    if (cached >= 0) return cached != 0;
    const int totalB = groupTotalB[size_t(g)], wandB = groupWandB[size_t(g)];
    if (wandB >= 3 && wandB * 10 >= totalB) {
      cached = 0;
      return false;
    }
    const std::vector<int>& drawn = by == &topCopy_ ? drawnTop : drawnBottom;
    std::vector<uint32_t> gv;
    for (int y = 0; y < height_; y += 2) {
      const int r = std::min(y / BR, R - 1);
      for (int cc = 0; cc < C; ++cc) {
        if (drawn[size_t(r) * C + cc] != g) continue;
        for (int x = cc * P; x < std::min(width_, (cc + 1) * P); x += 2)
          gv.push_back(px(&by->px[(size_t(y) * width_ + x) * 4]));
      }
    }
    if (gv.empty()) {
      cached = 0;
      return false;
    }
    std::sort(gv.begin(), gv.end());
    uint32_t best = gv[0];
    size_t bestRun = 0;
    for (size_t i = 0; i < gv.size();) {
      size_t j = i;
      while (j < gv.size() && gv[j] == gv[i]) ++j;
      if (j - i > bestRun) {
        bestRun = j - i;
        best = gv[i];
      }
      i = j;
    }
    size_t near = 0;
    for (uint32_t col : gv) near += sameColour(col, best);
    cached = (2 * near >= gv.size()) ? 1 : 0;
    return cached != 0;
  };
  std::vector<int> colMovedBlocks(size_t(C), 0);
  for (int i = 0; i < R * C; ++i)
    if (pageMoved_[size_t(i)]) ++colMovedBlocks[size_t(i % C)];
  std::vector<uint8_t> colNonUniformWand(size_t(C), 0);
  for (int c = 0; c < C; ++c) {
    if (!changingCol[size_t(c)] || colMovedBlocks[size_t(c)] > 1) continue;
    for (const FrameCopy* copy : {&topCopy_, &bottomCopy_}) {
      const std::vector<int>& drawn = copy == &topCopy_ ? drawnTop : drawnBottom;
      for (int r = 0; r < R; ++r) {
        const int g = drawn[size_t(r) * C + c];
        if (g >= 0 && groupWandB[size_t(g)] >= 3 && !isUniformSidebarGroup(g, copy)) {
          colNonUniformWand[size_t(c)] = 1;
          break;
        }
      }
      if (colNonUniformWand[size_t(c)]) break;
    }
  }
  const auto cellColour = [&](int c, long long from, long long step) -> uint32_t {
    const bool changing = changingCol[size_t(c)] != 0;
    std::vector<uint32_t> v;
    const FrameCopy* by = nullptr;
    const int own = ownerOf(from, c, &by);
    if (own >= 0) {
      // Under a pinned group as tall as a third of the screen in this column
      // (a side bar): its own background, the most common colour of the cell
      // over all the rows the group was drawn in (not the colour of the last
      // item of its list, a button of its own). In a column that held a tall
      // changing part, never smear a wandering advert/slideshow or photo (#3658).
      const std::vector<int>& drawn = by == &topCopy_ ? drawnTop : drawnBottom;
      int rows = 0;
      for (int r = 0; r < R; ++r) rows += drawn[size_t(r) * C + c] == own;
      if (changing && !isUniformSidebarGroup(own, by)) return page;
      if (rows * BR * 3 >= height_)
        for (int y = 0; y < height_; ++y) {
          if (drawn[size_t(std::min(y / BR, R - 1)) * C + c] != own) continue;
          for (int x = c * P; x < std::min(width_, (c + 1) * P); ++x) v.push_back(px(&by->px[(size_t(y) * width_ + x) * 4]));
        }
    }
    // Else the written rows above it (below, in the second pass).
    const bool fromGroup = !v.empty();
    for (long long p = from, seen = 0; !fromGroup && seen < 16 && p >= top_ && p < bottom_; p -= step) {
      if (store_->level(p, c) == 0 || store_->seenOnce(p, c)) continue;
      const std::vector<uint8_t>* r = rowAt(p);
      if (!r) break;
      for (int x = c * P; x < std::min(width_, (c + 1) * P); ++x) v.push_back(px(&(*r)[size_t(x) * 4]));
      ++seen;
    }
    if (v.empty()) return page;
    std::sort(v.begin(), v.end());
    uint32_t best = v[0];
    size_t bestRun = 0;
    for (size_t i = 0; i < v.size();) {
      size_t j = i;
      while (j < v.size() && v[j] == v[i]) ++j;
      if (j - i > bestRun) {
        bestRun = j - i;
        best = v[i];
      }
      i = j;
    }
    if (changing && !sameColour(best, page)) {
      if (fromGroup) {
        size_t near = 0;
        for (uint32_t col : v) near += sameColour(col, best);
        if (2 * near < v.size()) return page;
      } else if (colNonUniformWand[size_t(c)]) {
        return page;
      } else if (4 * bestRun < v.size()) {
        // Only inherit an actual flat background (>= 25% exact match) or a
        // smooth low-contrast gradient (>= 93.75% within +/-8 RGB, e.g. a
        // photo sky), never a textured advert or high-contrast photo (#3658).
        size_t near8 = 0;
        for (uint32_t col : v) {
          const unsigned d = std::max({absDiff(col & 255u, best & 255u),
                                       absDiff((col >> 8) & 255u, (best >> 8) & 255u),
                                       absDiff((col >> 16) & 255u, (best >> 16) & 255u)});
          near8 += d <= 8u;
        }
        if (near8 * 16 < v.size() * 15) return page;
      }
    }
    return best;
  };
  // Keep the actual holes before the fill marks them written. Unlike
  // fromFrames this accounts for pinned parts, both end screens and
  // even a single plain vote.
  std::vector<uint64_t> gaps(fromFrames.size());
  if (!gaps.empty()) {
    const size_t start = size_t(top_ - store_->origin) * store_->words;
    for (size_t i = 0; i < gaps.size(); ++i) gaps[i] = ~store_->prov[start + i];
  }
  const auto pass = [&](long long from, long long to, long long step) {
    std::fill(known.begin(), known.end(), 0);
    std::vector<long long> written(size_t(C), LLONG_MIN);
    for (long long p = from; p != to; p += step) {
      bool any = false;
      for (int c = 0; c < C; ++c) {
        if (store_->seenOnce(p, c)) continue;
        if (store_->level(p, c) > 0) {
          written[size_t(c)] = p;
          known[size_t(c)] = 0;
          continue;
        }
        if (written[size_t(c)] == LLONG_MIN) continue;
        if (!known[size_t(c)]) {
          colour[size_t(c)] = cellColour(c, written[size_t(c)], step);
          known[size_t(c)] = 1;
        }
        any = true;
      }
      if (!any) continue;
      for (int c = 0; c < C;) {
        auto hole = [&](int cc) { return store_->level(p, cc) == 0 && known[size_t(cc)]; };
        if (!hole(c)) {
          ++c;
          continue;
        }
        int e = c;
        while (e < C && hole(e)) {
          const uint32_t v = colour[size_t(e)];
          for (int x = e * P; x < std::min(width_, (e + 1) * P); ++x) std::memcpy(&fill[size_t(x) * 4], &v, 4);
          ++e;
        }
        const int x0 = c * P, x1 = std::min(width_, e * P);
        canvas_.writeSpan(p, x0, x1, &fill[size_t(x0) * 4]);
        for (int k = c; k < e; ++k) store_->set(p, k, 1);
        totals_.filledCells += e - c;
        c = e;
      }
    }
  };
  pass(top_, bottom_, 1);
  pass(bottom_ - 1, top_ - 1, -1);
  // A column with nothing written at all: the first screen's commonest colour.
  for (long long p = top_; p < bottom_; ++p)
    for (int c = 0; c < C;) {
      if (store_->level(p, c) > 0) {
        ++c;
        continue;
      }
      int e = c;
      while (e < C && store_->level(p, e) == 0) {
        for (int x = e * P; x < std::min(width_, (e + 1) * P); ++x) std::memcpy(&fill[size_t(x) * 4], &page, 4);
        ++e;
      }
      const int x0 = c * P, x1 = std::min(width_, e * P);
      canvas_.writeSpan(p, x0, x1, &fill[size_t(x0) * 4]);
      totals_.filledCells += e - c;
      c = e;
    }
  std::vector<uint8_t> staticCols(size_t(C), 0);
  {
    // Per block of a pinned part, where its rules draw it: 1 at the image's top, 2 at its end.
    std::vector<uint8_t> anchored(size_t(R) * C, 0);
    for (size_t i = 0; i < anchored.size(); ++i)
      if (label[i] >= 0) anchored[i] = topAnchored[size_t(label[i])] ? 1 : 2;
    drawStaticColumns(anchored, fromFrames, gaps, &staticCols);
    // Restore verified/provisional page-side sub-pixels of blocked non-static
    // edge cells (e.g. a terminal's scroll-highlight bar sharing cell 0 with
    // the first character of every line, #3257) wherever no frame wrote the
    // cell directly.
    if (!staticOff_ && !fromFrames.empty()) {
      const int words = store_->words;
      const auto markedCell = [&](long long p, int cell) {
        return (fromFrames[size_t(p - top_) * size_t(words) + size_t(cell >> 6)] >> (cell & 63)) & 1ull;
      };
      const auto hid = [&](const FrameCopy& copy, int cell, int y) {
        return copy.excl[size_t(std::min(y / BR, R - 1)) * C + size_t(cell)] != 0;
      };
      const int topStart = pageRow0 <= pageRow1 ? pageRow0 * BR : 0;
      const int topLimit = pageRow0 <= pageRow1 ? pageRow1 * BR : height_;
      const int botStart = pageRow0 <= pageRow1 ? (pageRow0 + 1) * BR : 0;
      const int botLimit = pageRow0 <= pageRow1 ? std::min(height_, (pageRow1 + 1) * BR) : height_;
      for (const PaneEdge& e : paneEdges_) {
        if (!e.dynamic || e.sharedCell < 0 || e.xFrom >= e.xTo) continue;
        const int c = e.sharedCell, cp = e.pageCell;
        if (!edgeStripFor(c, false) && !topCopy_.syncedAt && !bottomCopy_.syncedAt) continue;
        for (long long p = top_; p < bottom_; ++p) {
          if (!store_->has(p) || markedCell(p, c)) continue;
          if (const uint8_t* saved = edgePixelAt(c, p)) {
            canvas_.writeSpan(p, e.xFrom, e.xTo, saved + size_t(e.xFrom - c * P) * 4);
            continue;
          }
          const long long yt = topCopy_.syncedAt ? p - topCopy_.pos : -1;
          if (yt >= topStart && yt < topLimit && !hid(topCopy_, c, int(yt)) &&
              !pinned_[size_t(std::min(int(yt) / BR, R - 1)) * C + size_t(cp)]) {
            canvas_.writeSpan(p, e.xFrom, e.xTo, &topCopy_.px[(size_t(yt) * width_ + size_t(e.xFrom)) * 4]);
            continue;
          }
          const long long yb = bottomCopy_.syncedAt ? p - bottomCopy_.pos : -1;
          if (yb >= botStart && yb < botLimit && !hid(bottomCopy_, c, int(yb)) &&
              !pinned_[size_t(std::min(int(yb) / BR, R - 1)) * C + size_t(cp)]) {
            canvas_.writeSpan(p, e.xFrom, e.xTo, &bottomCopy_.px[(size_t(yb) * width_ + size_t(e.xFrom)) * 4]);
          }
        }
      }
    }
  }
  if (totals_.mismatched == 0 && wrongColourFill(unwritten, staticCols)) ++totals_.mismatched;
  return totals_;
}

bool ScrollTracker::wrongColourFill(const std::vector<uint64_t>& unwritten,
                                    const std::vector<uint8_t>& staticCols) const {
  // #3719 / #3657: when a page's background changes colour on the way down
  // (e.g. light to dark) while pinned bars or floating controls stay in the
  // opening colour, flushPending() restricts out-of-area plain votes to the
  // opening colour and finish()'s hole pass can smear that colour into the
  // switched section. Detect cells filled that way without changing a pixel.
  const long long totalH = bottom_ - top_;
  const long long loRow = height_ / 2;
  const long long hiRow = totalH - height_ / 2;
  const int C = cells_, P = opts_.cellPx, words = store_->words;
  if (hiRow <= loRow || cellHi_ <= cellLo_ || staticCols.size() != size_t(C) ||
      unwritten.size() != size_t(totalH) * size_t(words))
    return false;

  constexpr int kSwitchContrast = 56;  // ~22% of 0..255 luma: past light-grey box borders, catches dark/tinted bands
  constexpr int kMinRowBgCells = 8;    // >= 64 px of in-area plain cells to establish a row's background
  constexpr int kNearColRows = 128;    // vertical reach in the same column proving it belongs to the switched section
  constexpr int kColSampleStride = 4;
  constexpr int kMinColSamples = 4;
  constexpr int kMinRowWrongCells = 4;  // >= 32 px wide on one row
  constexpr int kMinWrongRows = 8;      // one full 8-row tracker block tall

  const int binTol = std::clamp(opts_.cellTolerance / 64, 1, 64);
  const int pageBin0 = std::min(255, int(pageCell_ / 64));
  const size_t interiorH = size_t(hiRow - loRow);

  const auto isUnwritten = [&](long long ri, int c) {
    return ((unwritten[size_t(ri) * size_t(words) + size_t(c >> 6)] >> (c & 63)) & 1) != 0;
  };
  // 0: hole filled in finish(); 1: out-of-area plain vote; 2: in-area plain vote; 3: frame/pinned/end write.
  const auto cellKind = [&](long long ri, int c) -> uint8_t {
    if (!isUnwritten(ri, c)) return 3;
    const long long p = top_ + ri;
    if (!store_->plain(p, c)) return 0;
    return store_->leadFromArea(p, c) ? 2 : 1;
  };
  const auto plainValAt = [&](long long ri, int c) -> uint8_t {
    return store_->plainVal[size_t(top_ + ri - store_->origin) * size_t(C) + size_t(c)];
  };

  // Per interior row: modal brightness of non-static in-area plain cells, kept
  // only where it departs clearly from the opening page background.
  std::vector<int16_t> rowBg(interiorH, -1);
  bool anySwitched = false;
  for (long long ri = loRow; ri < hiRow; ++ri) {
    std::array<int, 256> bins{};
    int cnt = 0;
    for (int c = cellLo_; c < cellHi_; ++c) {
      if (staticCols[size_t(c)] || cellKind(ri, c) != 2) continue;
      ++bins[plainValAt(ri, c)];
      ++cnt;
    }
    if (cnt < kMinRowBgCells) continue;
    int best = -1, bestN = 0, cur = 0;
    for (int b = 0; b <= std::min(255, binTol); ++b) cur += bins[size_t(b)];
    for (int b = 0; b < 256; ++b) {
      if (cur > bestN) {
        bestN = cur;
        best = b;
      }
      if (b - binTol >= 0) cur -= bins[size_t(b - binTol)];
      if (b + binTol + 1 < 256) cur += bins[size_t(b + binTol + 1)];
    }
    if (best >= 0 && 2 * bestN >= cnt && std::abs(best - pageBin0) >= kSwitchContrast) {
      rowBg[size_t(ri - loRow)] = int16_t(best);
      anySwitched = true;
    }
  }
  if (!anySwitched) return false;

  // Read back final canvas brightness only for switched interior rows that
  // actually have a non-static hole cell.
  std::vector<int> holeRowIdx(interiorH, -1);
  std::vector<int16_t> holeLum;
  std::vector<uint8_t> rowBuf;
  for (long long ri = loRow; ri < hiRow; ++ri) {
    if (rowBg[size_t(ri - loRow)] < 0) continue;
    bool hasHole = false;
    for (int c = cellLo_; c < cellHi_; ++c) {
      if (!staticCols[size_t(c)] && cellKind(ri, c) == 0) {
        hasHole = true;
        break;
      }
    }
    if (!hasHole) continue;
    if (rowBuf.empty()) rowBuf.resize(size_t(width_) * 4);
    if (!canvas_.readRow(top_ + ri, rowBuf.data())) continue;
    const int idx = int(holeLum.size() / size_t(C));
    holeRowIdx[size_t(ri - loRow)] = idx;
    holeLum.resize(size_t(idx + 1) * size_t(C), -1);
    int16_t* dst = &holeLum[size_t(idx) * size_t(C)];
    for (int c = cellLo_; c < cellHi_; ++c) {
      if (!staticCols[size_t(c)] && cellKind(ri, c) == 0) {
        const int x = std::min(width_ - 1, c * P + P / 2);
        const uint8_t* q = &rowBuf[size_t(x) * 4];
        dst[c] = int16_t((int(q[0]) + 2 * int(q[1]) + int(q[2])) / 4);
      }
    }
  }

  const auto wrongCellAt = [&](long long ri, int c) -> bool {
    const int rbg = rowBg[size_t(ri - loRow)];
    if (rbg < 0) return false;
    const uint8_t k = cellKind(ri, c);
    if (k != 0 && k != 1) return false;
    int v = -1;
    if (k == 1) {
      v = plainValAt(ri, c);
    } else {
      if (store_->hidden(top_ + ri, c)) return false;
      const int idx = holeRowIdx[size_t(ri - loRow)];
      if (idx >= 0) v = holeLum[size_t(idx) * size_t(C) + size_t(c)];
    }
    return v >= 0 && std::abs(v - rbg) >= kSwitchContrast;
  };

  // Modal brightness of in-area plain cells in column `c` over [a, b), sampled
  // from the edge closest to the non-plain run.
  const auto colWindowModal = [&](int c, long long a, long long b, bool fromBottom) -> int {
    a = std::max<long long>(0, a);
    b = std::min<long long>(totalH, b);
    std::array<int, kNearColRows / kColSampleStride + 1> vals{};
    int nv = 0;
    if (fromBottom) {
      for (long long q = b - 1; q >= a && nv < int(vals.size()); q -= kColSampleStride)
        if (cellKind(q, c) == 2) vals[size_t(nv++)] = plainValAt(q, c);
    } else {
      for (long long q = a; q < b && nv < int(vals.size()); q += kColSampleStride)
        if (cellKind(q, c) == 2) vals[size_t(nv++)] = plainValAt(q, c);
    }
    if (nv < kMinColSamples) return -1;
    int bestV = -1, bestN = 0;
    for (int i = 0; i < nv; ++i) {
      int n = 0;
      for (int j = 0; j < nv; ++j)
        if (std::abs(vals[j] - vals[i]) <= 2 * binTol) ++n;
      if (n > bestN) {
        bestN = n;
        bestV = vals[i];
      }
    }
    return 2 * bestN >= nv ? bestV : -1;
  };

  // For each non-static column, check contiguous vertical spans without
  // in-area plain cells. A filled/out-of-area cell inside such a span counts as
  // wrong-colour only when the same column shows the row's switched background
  // immediately above or below the span (within kNearColRows), so permanent
  // sidebars and contrasting panels never trigger.
  std::vector<int> rowWrong(interiorH, 0);
  for (int c = cellLo_; c < cellHi_; ++c) {
    if (staticCols[size_t(c)]) continue;
    bool anyCand = false;
    for (long long ri = loRow; ri < hiRow; ++ri) {
      if (wrongCellAt(ri, c)) {
        anyCand = true;
        break;
      }
    }
    if (!anyCand) continue;

    for (long long ri = 0; ri < totalH;) {
      if (cellKind(ri, c) == 2) {
        ++ri;
        continue;
      }
      const long long r0 = ri;
      while (ri < totalH && cellKind(ri, c) != 2) ++ri;
      const long long r1 = ri;
      const long long spanLo = std::max(r0, loRow);
      const long long spanHi = std::min(r1, hiRow);
      if (spanLo >= spanHi) continue;

      bool spanHasCand = false;
      for (long long p = spanLo; p < spanHi; ++p) {
        if (wrongCellAt(p, c)) {
          spanHasCand = true;
          break;
        }
      }
      if (!spanHasCand) continue;

      const int binA = colWindowModal(c, r0 - kNearColRows, r0, true);
      const int binB = colWindowModal(c, r1, r1 + kNearColRows, false);
      if (binA < 0 && binB < 0) continue;

      for (long long p = spanLo; p < spanHi; ++p) {
        if (!wrongCellAt(p, c)) continue;
        const int rbg = rowBg[size_t(p - loRow)];
        const bool nearA = (p - r0 < kNearColRows) && binA >= 0 && std::abs(binA - rbg) <= 2 * binTol;
        const bool nearB = (r1 - 1 - p < kNearColRows) && binB >= 0 && std::abs(binB - rbg) <= 2 * binTol;
        if (nearA || nearB) ++rowWrong[size_t(p - loRow)];
      }
    }
  }

  int wrongRows = 0;
  for (int n : rowWrong)
    if (n >= kMinRowWrongCells) ++wrongRows;
  return wrongRows >= kMinWrongRows;
}

}  // namespace putgd::scroll
