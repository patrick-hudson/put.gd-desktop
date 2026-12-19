// Scrolling capture at a fractional desktop scale (#2708): where a frame is,
// to a fraction of a row.
//
// At 125% a page scrolled by one logical pixel moves 1.25 rows of the
// stream, and the application filters each logical row into the rows it
// covers. A frame then matches the one before at no whole-row offset: every
// edge has a new sub-row phase. The whole-row search of ScrollTracker either
// refuses such frames or settles on a look-alike row of a repeating page.
//
// This matcher models a frame as the one before moved by s + f rows, f in
// [0, 1): row y of the new frame is (1 - f) times row y + s of the old one
// plus f times row y + s + 1. It screens every offset at once by FFT
// cross-correlation of column means (leaving out the cells under put.gd's
// own bar, which stands still), fits f in closed form at the strongest
// few offsets, and accepts the best fit only when its trimmed residual is
// small in absolute terms and every rival offset more than a row and a half
// away is beaten: by its residual, or by the samples on which the two
// predictions differ. Positions are kept unrounded and rounded once, when
// the frame is placed.
//
// Applications draw a page at fractional scale in one of three ways, learned
// from the first fits of a session: whole rows (no filtering; f is held at 0),
// the logical-pixel lattice (offsets are whole multiples of the scale; fits
// are snapped to it), or continuously (no constraint).
#pragma once

#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

namespace putgd::scroll::subpixel {

// One frame's features: per row, the cell means of R+2G+B (the tracker's
// signature cells over the compared columns), pairs of them for the screen.
struct Features {
  int h = 0, cf = 0, cs = 0, n = 0;
  int top = 0, bottom = 0;           // rows pinned across the whole width at either end
  std::vector<float> fit, smooth;    // h x cf: the cells; and smoothed down the rows (refinement only)
  std::vector<float> screen;         // h x cs, centred per column, pinned rows 0
  std::vector<uint8_t> informative;  // h x cf: the cell differs from a neighbour
  std::vector<int> informativeRows;  // prefix count of rows with at least four informative cells
  std::vector<double> energy;        // prefix sum per row of the screen's squares
  mutable std::vector<std::complex<double>> spectra;  // (cs / 2) x n, built when match() first needs them
  // The masked depth curve's inputs (#2708), built by match() for the mask it
  // was given and kept while that mask stays the same: the frame moves on
  // from incoming to reference with them.
  struct Masked {
    uint64_t key = 0;                 // the mask they were built for; 0: none built
    std::vector<float> value;         // h x cs: the screen cell less mid-grey, 0 where left out
    std::vector<uint8_t> kept;        // h x cs: 1 where the cell is compared
    std::vector<int> pattern;         // per screen column, which kept column it has
    std::vector<std::complex<double>> spectra;  // (cs / 2) x n, of value
    std::vector<int> groups;          // the column grouping `sums` was built for
    std::vector<std::complex<double>> sums;     // groups x n: per group, sum of value squared + i kept
  };
  mutable bool spectraReady = false;
  mutable Masked masked;
};

// Which samples may be compared: per row and fitted cell, 1 where the cell
// is not the page's (pinned, under the excluded rectangle, a playing video's
// band, or standing still where the page moved). `b` is in the incoming
// frame's rows, `a` in the other frame's. Either may be empty (nothing left
// out).
struct Mask {
  const uint8_t* b = nullptr;
  const uint8_t* a = nullptr;
};

enum class Model { Unknown, Whole, Lattice, Continuous };

struct Match {
  enum class Kind { Moved, Refused } kind = Kind::Refused;
  double offset = 0;  // rows the incoming frame lies below the other one (Moved)
  double residual = 0, rival = 0;
  const char* reason = "";
  // Refused, though the best fit is a movement that fits almost exactly: the
  // frame moved, only where to is not proved (a repeating page's period fits
  // too).
  bool movedUnproved = false;
};

class Matcher {
 public:
  explicit Matcher(double scale);
  ~Matcher();
  Matcher(const Matcher&) = delete;
  Matcher& operator=(const Matcher&) = delete;

  // Features from signature cells (sixteenths of the mean of R+2G+B per
  // cell): `cells` is h rows of `stride` cells, of which [c0, c1) are used.
  // top/bottom: rows pinned across the width at the frame's ends.
  void prepare(Features& out, const uint16_t* cells, int h, int stride, int c0, int c1, int top, int bottom) const;

  // Where `b` lies against `a`. hinted / hintSum: the movement hinted since
  // `a`; a hint further than an overlap can explain refuses the frame.
  Match match(const Features& a, const Features& b, const Mask& mask, bool hinted, long long hintSum) const;

  // Refit near `around` (rows of b below a): the smoothed sub-row
  // refinement, against `a` (the reference, or the keyframe). False when no
  // fit lands within three quarters of a row.
  bool refine(const Features& a, const Features& b, const Mask& mask, double around, double* offset) const;

  // A page position found for a frame, snapped to the logical-pixel lattice
  // while the session draws on it. Three fits in a row off the lattice end
  // that: the application draws continuously after all.
  double snap(double position);
  // A frame was placed at `position`: the first placed frames of a session
  // teach how its application draws.
  void learn(double position);

  Model model() const { return model_; }
  double scale() const { return scale_; }

 private:
  struct Fft;
  struct Fit {
    bool ok = false;
    int s = 0;
    double f = 0, pos = 0, rms = 0;
    int rows = 0;
    // Informative samples compared, and those the fit misses by more than
    // half the vote's gap (before the trim).
    int samples = 0, misses = 0;
  };
  Fit fit(const Features& a, const Features& b, const Mask& mask, int s, bool whole, bool smooth) const;
  void vote(const Features& a, const Features& b, const Mask& mask, const Fit& best, const Fit& rival, int* n,
            double* share) const;
  void spectra(const Features& f) const;
  void columnSpectra(const std::vector<float>& columns, const Features& f, std::vector<std::complex<double>>& out) const;
  // D(s), the mean squared difference of the screen cells at every offset,
  // into msd_. Masked: only cells neither mask leaves out count.
  void depth(const Features& a, const Features& b) const;
  bool maskedDepth(const Features& a, const Features& b, const Mask& mask, int minOverlap) const;
  void buildMasked(const Features& f, const uint8_t* mask, uint64_t key) const;
  void buildSums(const Features& f, const std::vector<int>& groups, int count) const;
  Fft& fftFor(int n) const;

  double scale_ = 1;
  Model model_ = Model::Unknown;
  int offLattice_ = 0, wholeVotes_ = 0, latticeVotes_ = 0, continuousVotes_ = 0;
  mutable std::unique_ptr<Fft> fft_;
  mutable std::vector<std::complex<double>> work_, product_;
  mutable std::vector<double> msd_, histSum_, histCount_;
  // Offsets of the last masked curve whose kept overlap is too thin to place
  // a frame on; empty for the unmasked curve.
  mutable std::vector<uint8_t> thin_;
};

}  // namespace putgd::scroll::subpixel
