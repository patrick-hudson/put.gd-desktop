// Sub-row matching at a fractional desktop scale (#2708). See ScrollSubpixel.h.
#include "ScrollSubpixel.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace putgd::scroll::subpixel {

namespace {

using cd = std::complex<double>;

// A cell differs from a neighbour by more than this (mean R+2G+B): it can
// tell offsets apart.
constexpr float kInformative = 48;
// The trimmed residual of an accepted fit, in grey levels: at most this, or
// kWholeResidual while the session draws whole rows (no filtering explains
// anything there).
constexpr double kResidual = 30, kWholeResidual = 6;
// The best fit leaves out the worst 15% of its samples: what a caret, a
// tooltip or a playing animation changed between the frames.
constexpr double kTrim = 0.85;
// Rows of the fit's own evidence: rows with at least four informative cells.
constexpr int kMinEvidenceRows = 16;
// A non-exact fit must draw evidence from at least this share of the incoming
// frame's informative rows (a thin sliver cannot override the rest of the frame).
constexpr double kMinCoverageShare = 0.45, kSliverExactRms = 1.0;
// Scattered per-column agreement: ignore at most one contiguous localized
// disagreeing band (e.g. a playing video or animation box), and refuse if more
// than kMaxScatteredBadCol of informative columns still have >= 25% of cells
// disagreeing by more than kColBadCell grey levels.
constexpr double kColBadCell = 25.0, kMaxScatteredBadCol = 0.08;
// Strong offsets of the screen fitted at all.
constexpr int kCandidates = 6;
// A rival offset is beaten by its residual (at least kRivalRatio times the
// best's plus kRivalAdd grey levels), or by the samples on which the two
// predictions differ by more than kVoteGap (at least kVoteSamples of them,
// kVoteShare explained better by the best).
constexpr double kRivalRatio = 1.5, kRivalAdd = 3, kVoteGap = 128, kVoteShare = 0.85;
constexpr int kVoteSamples = 30;
// Fits of the same offset: within a row and a half of the best.
constexpr double kSameOffset = 1.5;
// The render model: from the first kModelFits placed frames; a lattice fit is
// one within kLatticeTolerance of a multiple of the scale, a whole one within
// kWholeTolerance of a whole row. kOffLattice fits in a row off the lattice
// mean the application draws continuously after all.
constexpr int kModelFits = 8, kOffLattice = 3;
constexpr double kLatticeTolerance = 0.2, kWholeTolerance = 0.08;
// The smoothed refinement replaces the fit only within this of it.
constexpr double kRefineReach = 0.75;
constexpr int kHistBins = 1100;

}  // namespace

struct Matcher::Fft {
  int n = 0, lg = 0;
  // Each stage's twiddles in order, interleaved cos, sin of -2 pi i j / len:
  // stage len starts at len - 2 (in complex values), so a stage reads its
  // twiddles contiguously.
  std::vector<double> tw;
  std::vector<int> rev;
  explicit Fft(int size) : n(size) {
    while ((1 << lg) < n) ++lg;
    tw.resize(size_t(2 * n));
    for (int len = 2; len <= n; len <<= 1)
      for (int j = 0; j < len / 2; ++j) {
        const double a = -2 * std::numbers::pi * j / len;
        tw[size_t(2 * (len / 2 - 1 + j))] = std::cos(a);
        tw[size_t(2 * (len / 2 - 1 + j) + 1)] = std::sin(a);
      }
    rev.resize(size_t(n));
    for (int i = 0; i < n; ++i) {
      int r = 0;
      for (int b = 0; b < lg; ++b)
        if (i >> b & 1) r |= 1 << (lg - 1 - b);
      rev[size_t(i)] = r;
    }
  }
  void run(cd* data, bool inverse) const {
    double* a = reinterpret_cast<double*>(data);
    for (int i = 0; i < n; ++i)
      if (i < rev[size_t(i)]) {
        std::swap(a[2 * i], a[2 * rev[size_t(i)]]);
        std::swap(a[2 * i + 1], a[2 * rev[size_t(i)] + 1]);
      }
    stages(a, 2, inverse);
  }
  // The butterflies from stage len on, over data already in bit-reversed order.
  void stages(double* a, int first, bool inverse) const {
    const double sign = inverse ? -1.0 : 1.0;
    for (int len = first; len <= n; len <<= 1) {
      const int half = len >> 1;
      const double* w = &tw[size_t(2 * (half - 1))];
      for (int i = 0; i < n; i += len) {
        double* p = a + 2 * i;
        double* q = p + 2 * half;
        for (int j = 0; j < half; ++j) {
          const double wr = w[2 * j], wi = sign * w[2 * j + 1];
          const double vr = q[2 * j] * wr - q[2 * j + 1] * wi, vi = q[2 * j] * wi + q[2 * j + 1] * wr;
          const double ur = p[2 * j], ui = p[2 * j + 1];
          p[2 * j] = ur + vr;
          p[2 * j + 1] = ui + vi;
          q[2 * j] = ur - vr;
          q[2 * j + 1] = ui - vi;
        }
      }
    }
    if (inverse) {
      const double k = 1.0 / n;
      for (int i = 0; i < 2 * n; ++i) a[i] *= k;
    }
  }
};

Matcher::Matcher(double scale) : scale_(scale > 0 ? scale : 1) {}
Matcher::~Matcher() = default;

Matcher::Fft& Matcher::fftFor(int n) const {
  if (!fft_ || fft_->n != n) fft_ = std::make_unique<Fft>(n);
  return *fft_;
}

void Matcher::prepare(Features& F, const uint16_t* cells, int h, int stride, int c0, int c1, int top, int bottom) const {
  F.h = h;
  F.cf = std::max(0, c1 - c0);
  F.cs = (F.cf / 2) & ~1;
  F.top = std::clamp(top, 0, h);
  F.bottom = std::clamp(bottom, 0, h - F.top);
  const int C = F.cf, S = F.cs;
  F.fit.resize(size_t(h) * C);
  F.screen.resize(size_t(h) * S);
  for (int y = 0; y < h; ++y) {
    const uint16_t* in = cells + size_t(y) * stride + c0;
    float* g = F.fit.data() + size_t(y) * C;  // data(): C or S may be 0
    for (int c = 0; c < C; ++c) g[c] = float(in[c]) / 16.0f;
    float* s = F.screen.data() + size_t(y) * S;
    for (int c = 0; c < S; ++c) s[c] = 0.5f * (g[2 * c] + g[2 * c + 1]);
  }
  F.informative.assign(size_t(h) * C, 0);
  F.informativeRows.assign(size_t(h) + 1, 0);
  for (int y = 0; y < h; ++y) {
    int count = 0;
    if (y >= F.top && y < h - F.bottom && C > 0) {
      const float* g = &F.fit[size_t(y) * C];
      uint8_t* inf = &F.informative[size_t(y) * C];
      // A cell is informative when it differs from a neighbour above, below
      // or to the left by more than kInformative (rows at the frame's ends
      // compare only to the left).
      const bool inner = y > 0 && y < h - 1;
      inf[0] = inner && std::max(std::fabs(g[C] - g[0]), std::fabs(g[0] - g[-C])) > kInformative;
      if (inner) {
        for (int c = 1; c < C; ++c)
          inf[c] = std::max(std::max(std::fabs(g[c + C] - g[c]), std::fabs(g[c] - g[c - C])), std::fabs(g[c] - g[c - 1])) >
                   kInformative;
      } else {
        for (int c = 1; c < C; ++c) inf[c] = std::fabs(g[c] - g[c - 1]) > kInformative;
      }
      for (int c = 0; c < C; ++c) count += inf[c];
    }
    F.informativeRows[size_t(y) + 1] = F.informativeRows[size_t(y)] + (count >= 4);
  }
  // The screen columns centred (the squared differences stay the same), and
  // pinned rows 0 so they add nothing to the correlation.
  std::vector<double> mean(size_t(S), 0);
  for (int y = F.top; y < h - F.bottom; ++y)
    for (int c = 0; c < S; ++c) mean[size_t(c)] += F.screen[size_t(y) * S + c];
  for (double& m : mean) m /= std::max(1, h - F.top - F.bottom);
  F.energy.assign(size_t(h) + 1, 0);
  for (int y = 0; y < h; ++y) {
    const bool pinned = y < F.top || y >= h - F.bottom;
    double e = 0;
    for (int c = 0; c < S; ++c) {
      float& v = F.screen[size_t(y) * S + c];
      v = pinned ? 0.0f : float(v - mean[size_t(c)]);
      e += double(v) * v;
    }
    F.energy[size_t(y) + 1] = F.energy[size_t(y)] + e;
  }
  spectra(F);
  F.smooth = F.fit;
  for (int y = 1; y + 1 < h; ++y)
    for (int c = 0; c < C; ++c)
      F.smooth[size_t(y) * C + c] =
          0.25f * (F.fit[size_t(y - 1) * C + c] + 2 * F.fit[size_t(y) * C + c] + F.fit[size_t(y + 1) * C + c]);
}

void Matcher::spectra(Features& F) const {
  int n = 1;
  while (n < 2 * F.h) n <<= 1;
  F.n = n;
  const Fft& fft = fftFor(n);
  // Two screen columns to one complex transform.
  // The transform's input is zero past row h (h <= n / 2), so in bit-reversed
  // order every odd slot is zero and the first stage only copies each even
  // slot into the odd one after it: that stage is written out here, with the
  // bit reversal, and the transform runs from its second stage.
  F.spectra.resize(size_t(F.cs / 2) * n);
  for (int p = 0; p < F.cs / 2; ++p) {
    cd* z = &F.spectra[size_t(p) * n];
    for (int i = 0; i < n; i += 2) {
      const int y = fft.rev[size_t(i)];
      const cd v = y < F.h ? cd(F.screen[size_t(y) * F.cs + 2 * p], F.screen[size_t(y) * F.cs + 2 * p + 1]) : cd(0, 0);
      z[i] = v;
      z[i + 1] = v;
    }
    fft.stages(reinterpret_cast<double*>(z), 4, false);
  }
}

Matcher::Fit Matcher::fit(const Features& A, const Features& B, const Mask& mask, int s, bool whole, bool smooth) const {
  Fit R;
  const int H = B.h, C = B.cf;
  // Smoothing reaches a row into pinned rows: such rows stay out.
  const int pb = smooth && B.top ? 1 : 0, pa = smooth && A.top ? 1 : 0;
  const int qb = smooth && B.bottom ? 1 : 0, qa = smooth && A.bottom ? 1 : 0;
  const int r0 = std::max({0, -s, B.top + pb, A.top + pa - s});
  const int r1 = std::min({H, H - s - 1, H - B.bottom - qb, H - A.bottom - qa - s - 1});
  if (r1 - r0 < 8) return R;
  const std::vector<float>& ag = smooth ? A.smooth : A.fit;
  const std::vector<float>& bg = smooth ? B.smooth : B.fit;
  const auto out = [&](int y, int c) {
    return (mask.b && mask.b[size_t(y) * C + c]) ||
           (mask.a && (mask.a[size_t(y + s) * C + c] || mask.a[size_t(y + s + 1) * C + c]));
  };
  const bool masked = mask.b || mask.a;
  double sgg = 0, seg = 0;
  for (int y = r0; y < r1; ++y) {
    const float* b = &bg[size_t(y) * C];
    const float* a0 = &ag[size_t(y + s) * C];
    const float* a1 = a0 + C;
    if (!masked) {
      // Four running sums so the loop vectorizes.
      double gg[4] = {0, 0, 0, 0}, eg[4] = {0, 0, 0, 0};
      int c = 0;
      for (; c + 4 <= C; c += 4)
        for (int k = 0; k < 4; ++k) {
          const double g = a1[c + k] - a0[c + k], e = b[c + k] - a0[c + k];
          gg[k] += g * g;
          eg[k] += e * g;
        }
      for (; c < C; ++c) {
        const double g = a1[c] - a0[c], e = b[c] - a0[c];
        gg[0] += g * g;
        eg[0] += e * g;
      }
      sgg += (gg[0] + gg[1]) + (gg[2] + gg[3]);
      seg += (eg[0] + eg[1]) + (eg[2] + eg[3]);
      continue;
    }
    for (int c = 0; c < C; ++c) {
      if (out(y, c)) continue;
      const double g = a1[c] - a0[c], e = b[c] - a0[c];
      sgg += g * g;
      seg += e * g;
    }
  }
  const double f = whole ? 0.0 : std::clamp(sgg > 0 ? seg / sgg : 0.0, 0.0, 1.0);
  histSum_.assign(kHistBins, 0);
  histCount_.assign(kHistBins, 0);
  double ss = 0;
  int n = 0, rows = 0;
  for (int y = r0; y < r1; ++y) {
    const float* b = &bg[size_t(y) * C];
    const float* a0 = &ag[size_t(y + s) * C];
    const float* a1 = a0 + C;
    const uint8_t* inf = &B.informative[size_t(y) * C];
    int used = 0;
    for (int c = 0; c < C; ++c) {
      if (!inf[c] || (masked && out(y, c))) continue;
      const double r = b[c] - (a0[c] + f * (a1[c] - a0[c]));
      const int k = std::min(kHistBins - 1, int(std::fabs(r)));
      histSum_[size_t(k)] += r * r;
      histCount_[size_t(k)] += 1;
      ss += r * r;
      ++n;
      ++used;
    }
    rows += used >= 4;
  }
  if (n) {
    // The best kTrim of the samples, by their residual's size.
    const double keep = kTrim * n;
    double count = 0, sum = 0;
    for (int k = 0; k < kHistBins && count < keep; ++k) {
      const double take = std::min(histCount_[size_t(k)], keep - count);
      if (histCount_[size_t(k)] > 0) sum += histSum_[size_t(k)] * take / histCount_[size_t(k)];
      count += take;
    }
    ss = sum * n / std::max(1.0, count);
  }
  R.ok = true;
  R.s = s;
  R.f = f;
  R.pos = s + f;
  R.rows = rows;
  R.rms = n ? std::sqrt(ss / n) / 4.0 : 0.0;
  return R;
}

void Matcher::vote(const Features& A, const Features& B, const Mask& mask, const Fit& best, const Fit& rival, int* nOut,
                   double* shareOut) const {
  const int H = B.h, C = B.cf;
  const auto limits = [&](int s, int& lo, int& hi) {
    lo = std::max({0, -s, B.top, A.top - s});
    hi = std::min({H, H - s - 1, H - B.bottom, H - A.bottom - s - 1});
  };
  int b0, b1, q0, q1;
  limits(best.s, b0, b1);
  limits(rival.s, q0, q1);
  const int r0 = std::max(b0, q0), r1 = std::min(b1, q1);
  int n = 0, won = 0;
  for (int y = r0; y < r1; ++y) {
    const float* x = &B.fit[size_t(y) * C];
    const uint8_t* inf = &B.informative[size_t(y) * C];
    const float* pa = &A.fit[size_t(y + best.s) * C];
    const float* qa = &A.fit[size_t(y + rival.s) * C];
    for (int c = 0; c < C; ++c) {
      if (!inf[c] || (mask.b && mask.b[size_t(y) * C + c])) continue;
      if (mask.a && (mask.a[size_t(y + best.s) * C + c] || mask.a[size_t(y + best.s + 1) * C + c] ||
                     mask.a[size_t(y + rival.s) * C + c] || mask.a[size_t(y + rival.s + 1) * C + c]))
        continue;
      const double pb = pa[c] + best.f * (pa[c + C] - pa[c]), pr = qa[c] + rival.f * (qa[c + C] - qa[c]);
      if (std::fabs(pb - pr) <= kVoteGap) continue;
      ++n;
      if (std::fabs(x[c] - pb) < std::fabs(x[c] - pr)) ++won;
    }
  }
  *nOut = n;
  *shareOut = n ? double(won) / n : 0.0;
}

Match Matcher::match(const Features& A, const Features& B, const Mask& mask, bool hinted, long long hintSum) const {
  Match M;
  const int H = B.h;
  if (A.h != H || A.cf != B.cf || A.n != B.n || B.cs < 2) {
    M.reason = "size";
    return M;
  }
  const int top = std::max(A.top, B.top), bottom = std::max(A.bottom, B.bottom);
  const int minOverlap = std::max(48, int(std::ceil(0.08 * H)));
  const int feasible = H - minOverlap - top - bottom;
  if (feasible < 1) {
    M.reason = "no overlap";
    return M;
  }
  // The hint does not choose between candidates (it is often a whole burst
  // early or late): it only refuses a frame that it says moved further than
  // any overlap could show.
  if (hinted && std::llabs(hintSum) > feasible) {
    M.reason = "hint beyond overlap";
    return M;
  }
  // Mean squared difference of the screen columns at every offset, by one
  // inverse transform of the cross-power spectrum.
  const int N = A.n;
  product_.assign(size_t(N), cd(0, 0));
  for (int p = 0; p < A.cs / 2; ++p) {
    const double* x = reinterpret_cast<const double*>(&A.spectra[size_t(p) * N]);
    const double* y = reinterpret_cast<const double*>(&B.spectra[size_t(p) * N]);
    double* o = reinterpret_cast<double*>(product_.data());
    for (int k = 0; k < N; ++k) {
      o[2 * k] += x[2 * k] * y[2 * k] + x[2 * k + 1] * y[2 * k + 1];
      o[2 * k + 1] += x[2 * k + 1] * y[2 * k] - x[2 * k] * y[2 * k + 1];
    }
  }
  // Two real columns share a transform: the real cross-correlation is the
  // Hermitian part of their cross-power.
  work_.resize(size_t(N));
  for (int k = 0; k < N; ++k) work_[size_t(k)] = 0.5 * (product_[size_t(k)] + std::conj(product_[size_t((N - k) % N)]));
  fftFor(N).run(work_.data(), true);
  msd_.assign(size_t(2 * H - 1), 1e30);
  for (int s = -(H - 1); s <= H - 1; ++s) {
    const int r0 = std::max({0, -s, B.top, A.top - s}), r1 = std::min({H, H - s, H - B.bottom, H - A.bottom - s});
    if (r1 <= r0) continue;
    const double x = work_[size_t(((s % N) + N) % N)].real();
    msd_[size_t(s + H - 1)] = (A.energy[size_t(r1 + s)] - A.energy[size_t(r0 + s)] + B.energy[size_t(r1)] -
                                B.energy[size_t(r0)] - 2 * x) /
                               (double(r1 - r0) * A.cs);
  }
  const auto D = [&](int s) { return s >= -(H - 1) && s <= H - 1 ? msd_[size_t(s + H - 1)] : 1e30; };
  std::vector<int> minima;
  for (int s = -feasible; s <= feasible; ++s) {
    const double v = D(s);
    if (v < 1e29 && v <= D(s - 1) && v <= D(s + 1)) minima.push_back(s);
  }
  std::sort(minima.begin(), minima.end(), [&](int a, int b) { return D(a) < D(b); });
  if (int(minima.size()) > kCandidates) minima.resize(kCandidates);
  const bool whole = model_ == Model::Whole;
  std::vector<Fit> fits;
  for (int s : minima) {
    // The true offset lies between the minimum and its lower neighbour.
    const int s0 = whole ? s : (D(s + 1) < D(s - 1) ? s : s - 1);
    const Fit f = fit(A, B, mask, s0, whole, false);
    if (f.ok) fits.push_back(f);
  }
  // Stable: fits that tie keep the depth order of their minima.
  std::stable_sort(fits.begin(), fits.end(), [](const Fit& a, const Fit& b) { return a.rms < b.rms; });
  if (fits.empty()) {
    M.reason = "no candidate";
    return M;
  }
  const Fit& best = fits[0];
  M.residual = best.rms;
  // A refused frame with a movement that fits almost exactly moved, unless
  // standing still explains it as well: on a repeating page held still a
  // period fits as exactly as no movement, and only the samples where the two
  // differ (a row's number) tell them apart. Every near-exact moving fit is
  // tried: a wrong period can rank ahead of the true one, and neither it nor
  // standing still explains the row numbers.
  const auto refuse = [&](const char* why) {
    M.reason = why;
    Fit still;
    bool tried = false;
    for (const Fit& f : fits) {
      if (f.rms > kSliverExactRms) break;
      if (std::fabs(f.pos) < 0.5) continue;
      if (!tried) {
        still = fit(A, B, mask, 0, true, false);
        tried = true;
      }
      int n = 0;
      double share = 0;
      if (still.ok) vote(A, B, mask, f, still, &n, &share);
      if (!still.ok || (n >= kVoteSamples && share >= kVoteShare)) {
        M.movedUnproved = true;
        break;
      }
    }
    return M;
  };
  if (best.rows < kMinEvidenceRows) {
    return refuse("too little evidence");
  }
  if (best.rms > (whole ? kWholeResidual : kResidual)) {
    return refuse("residual");
  }
  const int infB = B.informativeRows[size_t(H)];
  if (best.rms > kSliverExactRms && best.rows < kMinCoverageShare * infB) {
    return refuse("low coverage");
  }
  {
    const int C = B.cf, s0 = best.s;
    const double f0 = best.f;
    const int r0 = std::max({0, -s0, B.top, A.top - s0});
    const int r1 = std::min({H, H - s0 - 1, H - B.bottom, H - A.bottom - s0 - 1});
    std::vector<int> colTot(size_t(C), 0), colBad(size_t(C), 0);
    for (int y = r0; y < r1; ++y) {
      const float* b = &B.fit[size_t(y) * C];
      const float* a0 = &A.fit[size_t(y + s0) * C];
      const float* a1 = a0 + C;
      const uint8_t* inf = &B.informative[size_t(y) * C];
      for (int c = 0; c < C; ++c) {
        if (!inf[c]) continue;
        if ((mask.b && mask.b[size_t(y) * C + c]) ||
            (mask.a && (mask.a[size_t(y + s0) * C + c] || mask.a[size_t(y + s0 + 1) * C + c])))
          continue;
        ++colTot[size_t(c)];
        if (std::fabs(b[c] - (a0[c] + f0 * (a1[c] - a0[c]))) > 4.0 * kColBadCell) ++colBad[size_t(c)];
      }
    }
    int infCols = 0, badCols = 0, bestRun = 0, curRun = 0, gap = 0;
    for (int c = 0; c < C; ++c) {
      if (colTot[size_t(c)] < 4) continue;
      ++infCols;
      if (colBad[size_t(c)] * 4 >= colTot[size_t(c)]) {
        ++badCols;
        curRun = (gap <= 2) ? (curRun + 1) : 1;
        gap = 0;
        if (curRun > bestRun) bestRun = curRun;
      } else {
        ++gap;
      }
    }
    if (infCols > 0 && double(badCols - bestRun) > kMaxScatteredBadCol * infCols) {
      return refuse("column mismatch");
    }
  }
  // Two motions in one frame (#2708 council 5): informative cells the best
  // fit leaves unexplained that another candidate offset explains, on at
  // least kMinEvidenceRows rows. Part of the frame moved one way and part
  // another (a playing video, a carousel band, a canvas): from one pair of
  // frames nothing tells which part is the page, so the frame is refused.
  {
    const int C = B.cf;
    // A cell the best fit misses by more than kColBadCell grey levels and the
    // rival predicts within half that (fit values are four times grey).
    const double badGap = 4.0 * kColBadCell, goodGap = 2.0 * kColBadCell;
    const int needRows = kMinEvidenceRows;
    for (size_t i = 1; i < fits.size(); ++i) {
      const Fit& r = fits[i];
      if (std::fabs(r.pos - best.pos) <= kSameOffset) continue;
      const int r0 = std::max({0, -best.s, -r.s, B.top, A.top - best.s, A.top - r.s});
      const int r1 = std::min({H, H - best.s - 1, H - r.s - 1, H - B.bottom, H - A.bottom - best.s - 1, H - A.bottom - r.s - 1});
      int rows = 0;
      for (int y = r0; y < r1 && rows < needRows; ++y) {
        const float* x = &B.fit[size_t(y) * C];
        const uint8_t* inf = &B.informative[size_t(y) * C];
        const float* pa = &A.fit[size_t(y + best.s) * C];
        const float* qa = &A.fit[size_t(y + r.s) * C];
        int n = 0;
        for (int c = 0; c < C; ++c) {
          if (!inf[c] || (mask.b && mask.b[size_t(y) * C + c])) continue;
          if (mask.a && (mask.a[size_t(y + best.s) * C + c] || mask.a[size_t(y + best.s + 1) * C + c] ||
                         mask.a[size_t(y + r.s) * C + c] || mask.a[size_t(y + r.s + 1) * C + c]))
            continue;
          const double pb = pa[c] + best.f * (pa[c + C] - pa[c]), pr = qa[c] + r.f * (qa[c + C] - qa[c]);
          if (std::fabs(x[c] - pb) > badGap && std::fabs(x[c] - pr) <= goodGap) ++n;
        }
        rows += n >= 4;
      }
      if (rows >= needRows) {
        return refuse("two motions");
      }
    }
  }
  double rivalBest = 1e9;
  for (size_t i = 1; i < fits.size(); ++i) {
    const Fit& r = fits[i];
    if (std::fabs(r.pos - best.pos) <= kSameOffset) continue;
    rivalBest = std::min(rivalBest, r.rms);
    if (r.rms >= kRivalRatio * best.rms + kRivalAdd) continue;
    int n = 0;
    double share = 0;
    vote(A, B, mask, best, r, &n, &share);
    if (n >= kVoteSamples && share >= kVoteShare) continue;
    M.rival = r.rms;
    return refuse("rival offset");
  }
  M.rival = rivalBest;
  double pos = best.pos;
  double refined = 0;
  if (!whole && refine(A, B, mask, pos, &refined)) pos = refined;
  M.offset = pos;
  M.kind = Match::Kind::Moved;
  return M;
}

bool Matcher::refine(const Features& A, const Features& B, const Mask& mask, double around, double* offset) const {
  if (model_ == Model::Whole) return false;
  Fit best;
  const int s1 = int(std::floor(around));
  for (int s = s1 - 1; s <= s1; ++s) {
    if (s <= -B.h || s >= B.h) continue;
    const Fit f = fit(A, B, mask, s, false, true);
    if (f.ok && (!best.ok || f.rms < best.rms)) best = f;
  }
  if (!best.ok || std::fabs(best.pos - around) >= kRefineReach) return false;
  *offset = best.pos;
  return true;
}

double Matcher::snap(double position) {
  if (model_ != Model::Lattice) return position;
  const double snapped = std::round(position / scale_) * scale_;
  // A fit off the lattice keeps its own estimate: snapping it could move a
  // correct position by up to half a step. kOffLattice of them in a row end
  // the lattice model.
  if (std::fabs(position - snapped) > kLatticeTolerance) {
    if (++offLattice_ >= kOffLattice) {
      model_ = Model::Continuous;
      offLattice_ = 0;
    }
    return position;
  }
  offLattice_ = 0;
  return snapped;
}

void Matcher::learn(double position) {
  if (model_ != Model::Unknown) return;
  const double whole = std::fabs(position - std::round(position));
  const double lattice = std::fabs(position / scale_ - std::round(position / scale_)) * scale_;
  if (whole < kWholeTolerance) ++wholeVotes_; else wholeVotes_ = -1000;
  if (lattice < kLatticeTolerance) ++latticeVotes_; else latticeVotes_ = -1000;
  if (whole >= kWholeTolerance && lattice >= kLatticeTolerance) ++continuousVotes_;
  if (wholeVotes_ >= kModelFits && latticeVotes_ < 0) model_ = Model::Whole;
  else if (latticeVotes_ >= kModelFits && wholeVotes_ < 0) model_ = Model::Lattice;
  else if (continuousVotes_ >= kModelFits) model_ = Model::Continuous;
}

}  // namespace putgd::scroll::subpixel
