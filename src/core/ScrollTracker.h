// Scrolling capture's matching engine (#1515): follows the picture of a region
// while its content scrolls, by whoever scrolls it, and composes the content
// into one page-space image. Dependency-free C++20, standard library only, so
// the same code runs in the tests without Qt. Pixels are 4 bytes, B,G,R,X.
//
// The band matcher (row signatures by brightness in column bands compared
// with a tolerance, candidates searched outward from the expected offset,
// motion mask, fixed header and footer, lookup of a frame inside the image
// already built, growth at both ends) is ported from wayscrollshot's
// src/stitch/band and mark-shot's crates/shot-stitch:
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
// What is put.gd's own (MIT, put.gd): pinned parts as blocks of the frame
// rather than rows and columns; the frame's layers (the page, and what moves
// otherwise: an inner scroll area, a side bar on its way into place), told
// apart by tiles and columns rather than by how much text each shows; two
// views of a cell before it counts as the page's, and a cell seen once
// written only after the next pair could find it pinned; the composition of
// what is pinned once; the check of an offset cell by cell; and the canvas.
//
// One frame, in order: signatures (the mean of R+2G+B per cell of 8 columns
// and per voting band, and where they are textured); still? (the frame shows
// what the last placed frame showed: no movement); the search (every offset
// that leaves more than a sliver of overlap, coarsely on up to 64 textured
// rows, then each basin on every row, then cells; a second look with the best
// layer's tiles left out when much of the frame did something else); the
// decision (the page's layer, then the best by cells, then the expected
// offset among exact repeats); the check against the image; else a lookup in
// the image; else skipped. A placed frame teaches the pinned mask and is
// composed.
#pragma once

#include "UnevenLines.h"

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace putgd::scroll {

// One frame of the captured region: BGRx rows, top to bottom.
struct FrameView {
  const uint8_t* data = nullptr;
  int width = 0;
  int height = 0;
  std::ptrdiff_t stride = 0;  // bytes per row, >= 4 * width
  const uint8_t* row(int y) const { return data + static_cast<std::ptrdiff_t>(y) * stride; }
};

struct TrackerOptions {
  // Columns left out of the vote at each side (scrollbars, shadows). They are
  // still composed like the rest.
  double sideMarginFraction = 0.04;
  // The composition unit: a cell is this many columns of one row. The pinned
  // mask is kept in blocks of blockRows such rows.
  int cellPx = 8;
  int blockRows = 8;
  // Voting bands across the compared columns (at most 64).
  int bands = 32;
  // Tolerances, in sixteenths of R+2G+B (one grey level of all three
  // channels is 64): two cells or bands agree within *Tolerance; a cell or
  // band is textured (it differs from the row above or below) by *Texture.
  // The band tolerance grows for narrow bands (it is the cell's scaled by
  // the square root of their widths, at least bandTolerance); "stayed" is
  // judged strictly, within an eighth of the cell tolerance.
  int bandTolerance = 160;
  int bandTexture = 192;
  int cellTolerance = 480;
  int cellTexture = 640;
  // An overlap is evidence only when it is no sliver: at least this many rows
  // and this share of the frame.
  int minOverlapRows = 48;
  double minOverlapFraction = 0.08;
  // Rows that hold agreeing textured cells, at the least.
  int minEvidenceRows = 16;
  // Within the tiles that move with the offset, the share of informative
  // lanes (textured, not pinned, not standing still) that must agree, by
  // bands and by cells. Cells mainly rank the candidates: between
  // neighbouring offsets, and between lines that differ in a few characters.
  double acceptBands = 0.85;
  double acceptCells = 0.50;
  // Or bands down to acceptBandsWithCells where cells agree on at least
  // acceptCellsStrong: text that the browser draws with other antialiasing
  // (Chrome switches between greyscale and subpixel text while it scrolls
  // a long GitHub page) moves every band's mean, while the cells of the
  // same glyphs still agree.
  double acceptBandsWithCells = 0.70;
  double acceptCellsStrong = 0.90;
  // The tiles (a band by 32 rows) that move with an offset must be at least
  // this share of the tiles that show something: the page is the largest
  // layer. A side bar that sticks, a strip at a pace of its own, an inner
  // scroll area are in the others.
  double minArea = 0.20;
  // The check against the image already built: the frame placed by the pair
  // contradicts the image when fewer than this share of its tiles that show
  // something agree with it.
  double keepShare = 0.40;
  // A place found again (after skipped frames, or by the image lookup away
  // from the pair's place): the image must agree in this share of the
  // candidate's own area of tiles (contradicted, with keepShare at least),
  // and the cells of its own layer in recoverCells.
  double recoverKeepShare = 0.80;
  double recoverCells = 0.95;
  // ... and no other place in the image may fit within this share of cells
  // of it (look-alikes: numbered paragraphs, a table's equal rows).
  double recoverTie = 0.05;
  // Per row of tiles, in the columns that mostly agree at the offset: rows
  // where moving tiles outnumber tiles that stood still, against rows where
  // the still ones do. At least this share: what moves is the page only when
  // it moves over the frame's height. An inner scroll area (a page's own
  // example box under the pointer) moves in a few rows while the text above
  // and below it in the same columns stands still.
  double minRowCoverage = 0.50;
  // A second look for another layer when the best candidate leaves at least
  // this share of the tiles neither moving with it nor standing still.
  double secondLayer = 0.20;
  // When nothing explains the frame and at least this share of it stood
  // still, the page did not move and something changed in place.
  double stillFallback = 0.50;
  // Where that much stood still, what moved is the page only when its rows
  // of tiles cover at least this share in its columns; where stillMostly of
  // it stood still, stillCoverageMostly. A page's code block that scrolled
  // under the pointer covered 0.62 with three quarters still; a page moving
  // under a header, side bars and an advertisement bar that nothing has
  // pinned yet covers 0.77 with half to two thirds still.
  double stillCoverage = 0.70;
  double stillMostly = 0.70;
  double stillCoverageMostly = 0.80;
  // Candidates below this share of agreeing bands are given up after a
  // coarse look.
  double coarseFloor = 0.30;
  // Candidates within this share of cells of the best are tied (content that
  // repeats); the expected offset decides between them or the frame is skipped.
  double tieCells = 0.012;
  // The frame did not move when this share of its textured cells stayed.
  double stillShare = 0.97;
  // Pinned: a block that stayed through this many consecutive moving steps
  // of at least learnMinStep rows (twice as many when only its flat inside
  // stayed). A block pinned once is released when it moves with the page
  // again.
  int pinAfterSteps = 2;
  int learnMinStep = 4;
  // Holes in a pinned part up to this share of the frame height are closed
  // (the flat inside of a floating box has no texture to vote with).
  double closeFraction = 0.34;
  // ... and gaps across up to this share of the frame width.
  double closeWidthFraction = 0.15;
  // Height cap of the image, all rows.
  long long maxOutputRows = 32000;
  // Frames in a row that could not be placed make the state Lost once there
  // are at least lostAfterSkips of them and, for frames that carry a time,
  // lostAfterMs have passed since the last frame placed or taken as still.
  // A wall-clock window, so a faster source does not lose the page sooner:
  // at 30 frames a second the second skipped frame comes about 67 ms after
  // the last placed one, at 60 the fourth (#2064). Frames without a time
  // (the replay tool, tests) count frames only.
  int lostAfterSkips = 2;
  int lostAfterMs = 60;
  // A frame of a person's scrolling that begins or ends with this many blank
  // rows nothing has shown before waits for the next one, for this long at
  // most (SkipReason::HalfDrawn). Frames without a time never wait.
  int halfDrawnRows = 64;
  int halfDrawnMs = 100;
};

// The image is written to a canvas the caller owns: page rows, 0 the first
// frame's first row, negative above it. A test backs it with memory, the
// helper with its spool file. The engine never holds the image.
class TrackerCanvas {
 public:
  virtual ~TrackerCanvas() = default;
  // Pixels [x0, x1) of page row `row`, BGRx. A row written for the first
  // time extends the extent; rows between are zero until written.
  virtual void writeSpan(long long row, int x0, int x1, const uint8_t* bgrx) = 0;
  // The whole row as written so far. False outside the extent.
  virtual bool readRow(long long row, uint8_t* bgrx) const = 0;
  // Rows [top, bottom) have been written to.
  virtual long long top() const = 0;
  virtual long long bottom() const = 0;
};

// The canvas in memory, for tests and the replay tool.
class MemoryCanvas final : public TrackerCanvas {
 public:
  explicit MemoryCanvas(int width) : width_(width) {}
  void writeSpan(long long row, int x0, int x1, const uint8_t* bgrx) override;
  bool readRow(long long row, uint8_t* bgrx) const override;
  long long top() const override { return top_; }
  long long bottom() const override { return top_ + rows_; }
  int width() const { return width_; }
  // Rows [from, to) packed, BGRx.
  std::vector<uint8_t> image(long long from, long long to) const;

 private:
  static constexpr long long kChunkRows = 256;
  uint8_t* rowPtr(long long row, bool create);
  int width_;
  long long top_ = 0, rows_ = 0;  // extent
  std::map<long long, std::vector<uint8_t>> chunks_;
  uint8_t* cached_ = nullptr;
  long long cachedChunk_ = 0;
};

// What the driver expects of a frame: how far the content moved since the
// frame before it (not since the last placed one), and how far that may be
// off. put.gd's own wheel steps know it; a person's scrolling does not.
// Offsets, their sum and the uncertainty count up to four frame heights.
struct TrackerHint {
  bool known = false;
  int offset = 0;
  int uncertainty = 0;
  // Whole notches still unaccounted for from the last wheel send. Only
  // exact whole-notch snaps can use this separately from the timing hint.
  int notchPixels = 0;
  int sentNotches = 0;
  // The driver turns the wheel, also where it doesn't know how far the page goes.
  bool driven = false;
};

// A rectangle of the frame in frame pixels: x, y its top left corner. Empty
// when w or h is not positive.
struct TrackerRect {
  int x = 0, y = 0, w = 0, h = 0;
  bool empty() const { return w <= 0 || h <= 0; }
};

enum class TrackStatus {
  Placed,      // the frame's place in the page is proved (the first frame too)
  NoMovement,  // the content did not move (changes in place are ignored)
  Skipped,     // no place could be proved; nothing was written
  CapReached,  // the image is at its height cap; nothing more is written
  Invalid,     // the frame's size differs from the first frame's, it is under two cells
               // wide or two block rows high, or no data
};
const char* toString(TrackStatus);

enum class SkipReason {
  None,
  NoEvidence,  // nothing textured to compare (a blank stretch) and no hint
  NoMatch,     // no offset explains the frame (it moved too far, or is another page)
  Ambiguous,   // the content repeats and the expected offset cannot decide
  Contradicted,// the offset found against the last frame disagrees with the image
  HalfDrawn,   // the frame begins or ends with blank rows nothing has shown before: the browser may
               // still be drawing it, so it waits for the next one (TrackerOptions::halfDrawnMs)
};
const char* toString(SkipReason);

enum class TrackState {
  Waiting,    // no frame yet
  Following,  // the last frame was placed or did not move
  Lost,       // frames are being skipped: the bar says "Scroll back a little"
  Capped,     // the height cap was reached
};
const char* toString(TrackState);

struct TrackResult {
  TrackStatus status = TrackStatus::Skipped;
  SkipReason reason = SkipReason::None;
  int offset = 0;              // content movement since the last placed frame, + downwards
  long long position = 0;      // page row of the frame's first row (placed frames)
  int addedTop = 0, addedBottom = 0;  // rows the image grew by
  double confidence = 0;       // agreeing share of the compared cells
  bool byExpectation = false;  // repeating content: the expected offset chose among equal candidates
  bool onHint = false;         // placed on the driver's hint alone (nothing to compare)
  bool recovered = false;      // found inside the image after skipped frames
  // NoMovement with nothing proved (most of the frame stood still, nothing
  // moved as the page): the sum of hints since the last placed frame is kept
  // for the next frame. A frame proved still starts the sum again.
  bool hintsKept = false;
  // The offset the frame was expected at: the sum of the driver's hints
  // since the last placed frame (hinted), else the last pace.
  int expected = 0;
  bool hinted = false;
  // Rows of the frame with texture outside what is pinned, the excluded
  // rectangle and the side margins: 0 is a frame that shows nothing of the
  // page (a blank stretch between a header and a footer).
  int texturedRows = 0;
  TrackState state = TrackState::Waiting;
};

struct TrackTotals {
  int frames = 0, placed = 0, noMovement = 0, skipped = 0, invalid = 0;
  int longestSkipRun = 0;
  int recovered = 0;
  int byExpectation = 0;
  int onHint = 0;              // placements on the hint alone: a gap bridged without evidence
  int pinnedRegions = 0;       // pinned parts found (connected regions of the final mask)
  bool capReached = false;
  long long top = 0, bottom = 0;  // the image's extent in page rows
  // Under the excluded rectangle (ScrollTracker::setExcluded), in rows of the
  // image: cells that only the rectangle kept from being seen (every placed
  // frame that held them had them under it), filled with the plain colour,
  // and the rows that hold them. 0 when every such cell was shown outside it.
  // Also every cell of a row that no placed frame covered at all (none should
  // be: a placement on the hint alone must overlap the image).
  long long hiddenCells = 0, hiddenRows = 0;
  // Frames that do not show what the image holds where the tracker put them:
  // of those that scrolled back over rows the image had, and the newest one,
  // looked at once more in finish(). Above 0 the image has rows missing or
  // repeated though every frame matched the one before it: a jump to a place
  // that looks alike, movement taken for standing still (#2828, #2819), steps
  // that may have joined two places that look alike (#3006, see doubtfulStep),
  // or a stretch whose background changed colour where holes or plain votes
  // were filled with a contrasting colour (#3719, #3657). Nothing is refused
  // or drawn differently for it.
  int mismatched = 0;
  // Frames that may belong on the other side of the one before: a strip of
  // the page that appears again fits there, and another step has about as
  // much for it (#2804, see orderUnsure). Drawn as they are all the same.
  int orderUnsure = 0;
  // Cells of the image that no frame gave: finish() filled them with a
  // neighbour's colour or the plain one. For the log only.
  long long filledCells = 0;
};

class ScrollTracker {
 public:
  ScrollTracker(TrackerCanvas& canvas, TrackerOptions options = {});
  ~ScrollTracker();
  ScrollTracker(const ScrollTracker&) = delete;
  ScrollTracker& operator=(const ScrollTracker&) = delete;

  // atMs: when the frame was grabbed (any monotonic milliseconds), or -1.
  TrackResult addFrame(const FrameView& frame, TrackerHint hint = {}, long long atMs = -1);
  // No frame came until nowMs (the frames' clock): a skip run of at least
  // lostAfterSkips frames whose lostAfterMs are up is Lost now. A stream
  // that sends only damage may send nothing more for a while, and a capture
  // that ends sends nothing more at all (LLONG_MAX): such a run is never left
  // Following (Sol on #2071). A frame that waited long enough for another
  // (SkipReason::HalfDrawn) is placed.
  void expire(long long nowMs);
  // Places the frame that waits for another, if there is one, now.
  void placeWaiting(long long atMs);
  // What became of a frame that had waited, once: it is placed before the next
  // one where that shows that the page really is blank there, by expire, by
  // placeWaiting or by finish. A frame that is dropped says nothing.
  std::optional<TrackResult> takeWaited() { return std::exchange(waited_, {}); }
  // The driver takes back what its hints said since the last placed frame:
  // a step that ended without moving the page. The sum of hints starts again,
  // as after a frame proved still.
  void forgetHints();
  // Would a wheel step of this size look exactly like standing still?
  bool repeatsAt(int rows) const;
  // A rectangle of the frame that is not the application (put.gd's own bar
  // drawn inside the region). Its cells never vote, never count as evidence
  // or contradiction, are never composed and never drawn as a pinned part:
  // the page rows under it come from frames in which they are clear, as under
  // a pinned box. It is rounded out to whole cells (cellPx columns) and block
  // rows (blockRows rows). Set it before the first frame or between frames;
  // it applies from the next addFrame(). An empty rectangle clears it.
  //
  // What no frame shows clear. When the rectangle spans every cell of the
  // width and touches the frame's top or bottom edge (a bar across the
  // bottom of the region), the frame rows it covers there never count for
  // the extent: the image ends above such a bar, also at the page's end, and
  // addedTop/addedBottom never include them. Any other cell under it that no
  // frame showed clear (a bar over part of the width at the page's very end
  // or start) is filled in finish() like anything else no frame showed
  // clear, with the plain colour of its column (the most common colour of
  // the written rows beside it), and counted in TrackTotals::hiddenCells and
  // hiddenRows.
  void setExcluded(TrackerRect rect);
  TrackerRect excluded() const { return excludedRect_; }
  // Writes what is pinned once (at the top as the first screen showed it, at
  // the bottom as the last), fills what no frame showed clear, and returns
  // the extent. No frame is taken after it. `screen` is the frame given last,
  // where the caller still has it: see clearVeil().
  TrackTotals finish(const FrameView* screen = nullptr);

  TrackState state() const { return state_; }
  const TrackTotals& totals() const { return totals_; }
  long long top() const { return top_; }
  long long bottom() const { return bottom_; }
  long long height() const { return hasFrame_ ? bottom_ - top_ : 0; }
  const TrackerOptions& options() const { return opts_; }

  // Diagnostics for tests and the replay tool: the pinned mask in blocks of
  // the frame (blockRows x cellPx), row-major, 1 where pinned.
  std::vector<uint8_t> pinnedMask(int& blockCols, int& blockRowsOut) const;

  struct Signature;  // per-frame row signatures (ScrollTracker.cpp)
  struct Store;      // per page row: what is written, and its band signature

 private:
  struct Candidate {
    int d = 0;
    double bands = 0, cells = 0;         // agreeing share of all informative lanes (the ranking)
    double area = 0;         // tiles that move with d, of the tiles that show something
    double other = 0;        // tiles that neither move with d nor stood still
    int movingTiles = 0;
    std::vector<uint8_t> moving;  // per tile: 1 moves with d, 2 shows something else (it disagrees or stood still), 0 blank
    std::vector<uint16_t> tileAgree, tileInf;  // agreeing and compared cells per tile
    double bandsKept = 0, cellsKept = 0;  // agreement within the moving tiles (the acceptance)
    // Share of kept moving band agreements not contradicted by a masked-out
    // immediate vertical neighbour on a one-sided textured lane (#2704, #2705).
    double edgeKept = 1.0;
    double coverage = 0;     // rows of tiles that moved, against rows that stood still, in its columns
    int informative = 0, rows = 0;
    bool accepted = false;
    // At least half the rows of evidence, and acceptable but for its rows or
    // agreeing strongly whatever its row coverage: the page's last lines
    // above a blank tail (see decide).
    bool fewRows = false;
    // Per row of tiles of the frame: 0 where no cell was compared, 1 where
    // every compared cell agreed, 2 where one disagreed (see decide).
    std::vector<uint8_t> rowVerdicts;
    // Listed for how much of the frame it explains only (see decide).
    bool extra = false;
  };
  // Agreeing and informative lanes per tile (a voting band by kTileRows rows
  // of the incoming frame), for one candidate.
  struct Tally {
    std::vector<uint16_t> agree, inf, edgeAgree;
    int bands = 0;
    unsigned agreeSum = 0, infSum = 0;
    int rows = 0, texturedRows = 0;
    void clear(int bandCount, int height);
    void total();
    double share() const { return infSum ? double(agreeSum) / infSum : 0.0; }
    // The page's tiles at this offset: those that mostly agree.
    bool keptTile(size_t i) const { return inf[i] > 0 && 2 * agree[i] >= inf[i]; }
  };

  void computeExcluded(const Signature& cur, const Signature& ref, long long refPos);
  void refreshRefIncl(long long refPos);
  bool leaveOutRowInFront(const Signature& cur, const Signature& ref);
  void leaveOutFront(const Signature& cur, const Signature& ref);
  void bandTally(const Signature& cur, const Signature& ref, int d, Tally& t) const;
  void cellTally(const Signature& cur, const Signature& ref, int d, Tally& t, int every = 2) const;
  void storeBandTally(const Signature& cur, long long pos, int rowStep, Tally& t) const;
  void storeCellSigs(long long from, int n, std::vector<uint16_t>& sigs, std::vector<uint8_t>& have) const;
  void storeCellTally(const Signature& cur, long long pos, const std::vector<uint16_t>& sigs, const std::vector<uint8_t>& have,
                      long long from, Tally& t) const;
  void judge(Candidate& c, const Tally& bands, const Tally& cells, int y0, int y1,
             bool allowAllMovingCols = false, int minOverlapOverride = -1) const;
  bool stillTile(size_t i) const;
  bool boxed(const Candidate& c) const;
  int texturedRowCount(const Signature& sig) const;
  double coarseShare(const Signature& cur, const Signature& ref, int d, double abortBelow,
                     const std::vector<uint16_t>& incl) const;
  void searchPass(const Signature& cur, const Signature& ref, int expected, const std::vector<uint16_t>& incl,
                  std::vector<Candidate>& out, double floorOverride = -1.0) const;
  void toTheRow(const Signature& cur, const Signature& ref, Candidate& c) const;
  void searchByCells(const Signature& cur, const Signature& ref, int expected, int uncertainty,
                     std::vector<Candidate>& out) const;
  std::vector<Candidate> searchNarrowOverlap(const Signature& cur, const Signature& ref, int expected,
                                             bool hinted = false, double* repeatFloor = nullptr) const;
  double storeCoarseShare(const Signature& cur, long long pos, double abortBelow) const;
  std::vector<int> pickPeaks(const std::vector<float>& coarse, double floor, long long center) const;
  // redrawn: not still, yet the same picture drawn anew in place (see kRedrawTolerance).
  int markShift(const Signature& cur, const Signature& ref) const;
  bool stillFrame(const Signature& cur, const Signature& ref, long long refPos, double* share,
                  bool* redrawn = nullptr) const;
  std::vector<Candidate> searchPair(const Signature& cur, const Signature& ref, int expected,
                                    double floorOverride = -1.0) const;
  std::vector<Candidate> searchStore(const Signature& cur, long long expectedPos, long long lo, long long hi,
                                     size_t maxPeaks) const;
  // The slice of the image a lost frame looks through after the near window,
  // and where the next one starts.
  static constexpr long long kSweepRows = 4096;
  long long sweep_ = LLONG_MIN;
  bool explains(unsigned agree, unsigned inf) const;
  // Of the tiles that two candidates could both explain: those only the one does
  // where the other disagrees, and the other way round; all that the other does
  // and those that both do; and there, how many cells fewer disagree with the
  // other (a digit).
  struct Explained {
    int a = 0, b = 0, byB = 0, both = 0, lessB = 0;
  };
  Explained explainedAlone(const Candidate& a, const Candidate& b) const;
  const Candidate* betterStep(const std::vector<Candidate>& cands, const Candidate& pick, int expected,
                              int uncertainty) const;
  int decide(std::vector<Candidate>& cands, int expected, int uncertainty, bool hinted,
             bool* byExpectation, SkipReason* why, int* unexplainedPick, bool rejectEdgePhantom,
             const Signature* cur = nullptr, const Signature* ref = nullptr) const;
  int choose(std::vector<Candidate>& cands, int expected, int uncertainty, bool hinted,
             bool* byExpectation, SkipReason* why, int* unexplainedPick,
             bool rejectEdgePhantom) const;
  static std::vector<uint8_t> rowVerdicts(const Tally& cells);
  static bool disagreesInMostRows(const std::vector<uint8_t>& rows);
  bool observeDynamic(const Signature& cur, const Signature& other, long long curPos, long long otherPos,
                      const std::vector<Candidate>* cands, int pick, bool verifyAgreement);
  void watchVeils(const std::vector<uint8_t>& rows, long long curPos, int dp);
  void doubt(long long p, int k);
  struct Bar;
  long long startWent(int side) const;
  bool startFits(int k0, int k1, int side, const Bar& bar) const;
  void restoreStart(int k, int side, const Bar& bar);
  void keepStart(const FrameView& f, const Signature& cur, bool first, long long pos);
  enum class Veiled { No, Perhaps, Yes };
  Veiled underVeil(int k, int from, int to) const;
  bool veiledCells(int y, std::vector<uint64_t>& out) const;
  void snapshotDynamic(const FrameView& frame, long long pos, const Signature& cur, const Signature& ref, int d);
  const Signature* prevSig() const;
  // The frame with its lines on the rows they have in the last placed one, where
  // they moved unevenly (UnevenLines.h); its signature in work_ then is of that.
  FrameView onSameRows(const FrameView& given);
  FrameView straighten(const FrameView& given);  // by shift_, into straight_
  bool contradicted(const Signature& cur, long long pos, double keepShare) const;
  bool lookAlike(const Signature& cur, long long pos, const std::vector<long long>& known) const;
  int diagramStep(const Signature& cur, const Signature& ref) const;
  bool verifiedRedraw(const FrameView& frame, const Signature& cur, const Signature& ref, const Candidate& c) const;
  // rowsDiffer: the share of its rows of tiles in which some cell disagrees.
  double wholeCells(const Signature& cur, const Signature& ref, int d, double* rowsDiffer = nullptr) const;
  // With `moved`, only on the tiles that moved with that candidate, whose rows
  // of the incoming frame lie `shift` above those of `sig`.
  double selfRepeat(const Signature& sig, int y0, int y1, long long sigPos, const Candidate* moved = nullptr,
                    int shift = 0) const;
  bool repeatingMatch(const Signature& cur, const Candidate& c) const;
  int rowStep(const Signature& sig, const uint16_t* closed) const;
  int findRowStep(const Signature& sig, const uint16_t* closed) const;
  mutable const Signature* rowStepOf_ = nullptr;  // the frame rowStep_ was found in, with rowStepClosed_
  mutable std::vector<uint16_t> rowStepClosed_;
  mutable int rowStep_ = 0;
  bool sameCell(const Signature& a, int y, const Signature& b, int z, int c) const;
  void closeRowInFront(const Signature& sig, std::vector<uint16_t>& closed, int step) const;
  void closeBesideList(const Signature& sig, const Signature& other, std::vector<uint16_t>& closed, int step) const;
  bool movedByRows(const Signature& cur, const Signature& ref, const std::vector<uint16_t>& curClosed,
                   const std::vector<uint16_t>& refClosed, int step) const;
  // True when the frame has repeating rows (rowStep > 0) and the candidate's
  // moving overlap rests on repeating boilerplate rather than distinctive cells
  // that actually agree (#3510).
  bool lacksDistinctiveRows(const Signature& cur, const Signature& ref, const Candidate& c) const;
  // When peerOffsets is supplied (refusal-only pair checks in addFrame), also
  // run the joint-frame check across strictly larger-overlap accepted peers.
  bool overlapRepeats(const Signature& cur, const Signature& ref, int d, double* shareOut = nullptr,
                      const std::vector<int>* peerOffsets = nullptr) const;
  // Frames skipped since the last placed frame (a frame that only stood
  // still while nothing was proved does not end the count).
  int skipsSincePlaced_ = 0;
  // What storeCells saw: cells of the rows, those the image has written,
  // and rows with two agreeing cells or more.
  struct StoreFit {
    long long cells = 0, written = 0;
    int rows = 0;
  };
  double storeCells(const Signature& cur, long long pos, int y0, int y1, StoreFit* fit) const;
  bool recoveryConflict(const Signature& cur, long long at, const Signature* previous = nullptr, int step = 0) const;
  // How a frame agrees with the image's own pixels at pos: the cells that
  // show something, the rows of tiles and the bands that hold them, and of
  // both those off by a tenth of their cells or more.
  struct ImageFit {
    int cells = 0, agree = 0;
    int tileRows = 0;  // all of the frame's
    int rows = 0, rowsOff = 0;
    int bands = 0, bandsOff = 0;
  };
  ImageFit imageFit(const Signature& cur, long long pos, const Signature* before, int step) const;
  static bool mismatches(const ImageFit& fit);
  bool wrongColourFill(const std::vector<uint64_t>& unwritten, const std::vector<uint8_t>& staticCols) const;
  bool doubtfulStep(const Signature& cur, const Signature& ref, int d, double agree) const;
  bool orderUnsure(const Signature& cur, const Signature& ref, const std::vector<Candidate>& places, const Candidate& strip) const;
  bool fitsBetweenRows(const Signature& cur, const Signature& ref, int strip) const;
  void noteSteady(const Signature& cur);
  // The newest frame, while the tracker says where it is (placed, or not
  // moved; a skipped one has no place). It points into last_, prev_ or
  // work_ and holds until the next frame's signatures are computed.
  const Signature* newest_ = nullptr;
  // The newest frame as it came (its cells), how its lines were put back on
  // their rows, and the frame that gave. Empty where nothing had to be.
  std::vector<uint16_t> given_;
  std::optional<LineShift> shift_;
  std::vector<uint8_t> straight_;
  std::vector<uint8_t> goneRow_;  // the pixels of row shift_->gone
  // The cells of last_ as it came.
  std::vector<uint16_t> lastGiven_;
  // The last frame placed, as it was taken, and where: kept once lines moved
  // unevenly, for the row that such a frame loses at its edge.
  std::vector<uint8_t> taken_;
  std::optional<long long> takenPos_;
  // height * cells: what each cell of the screen showed when it last changed,
  // and when that was, in milliseconds since the first frame. steadyNow_ is the
  // newest frame's time, movedAt_ that of the newest one placed further on.
  std::vector<uint16_t> steady_;
  std::vector<uint32_t> steadyAt_;
  uint32_t steadyNow_ = 0, movedAt_ = 0;
  long long firstAt_ = -1;  // the first frame time given
  long long comparedAt_ = -1;  // when a placed frame was last compared with the image
  void learn(const Signature& cur, const Signature& ref, int d);
  void closeMask();
  void close(const std::vector<uint8_t>& src, std::vector<uint8_t>& out, bool lists = false) const;
  void blockedWords(std::vector<uint64_t>& out) const;
  void writeCells(long long p, const uint8_t* row, const uint16_t* bands, const uint16_t* tex, const uint64_t* mask,
                  int level, const uint64_t* blocked);
  void flushPending(const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area, const std::vector<uint64_t>& near,
                    bool finishing);
  void pageArea(std::vector<uint64_t>& out, std::vector<uint64_t>* near = nullptr) const;
  void compose(const FrameView& frame, const Signature& cur, const Signature* ref, int d, long long pos,
               TrackResult& r);
  struct FrameCopy {
    std::vector<uint8_t> px;       // the frame's pixels, where tag says so
    std::vector<uint32_t> tag;     // per block: the serial of the copy that wrote it
    std::vector<uint16_t> bands;   // full-frame band values when all blocks were kept
    uint32_t serial = 0;
    long long pos = 0;
    unsigned bgCell = 0;
    bool bgSwitched = false;
    // The placed frame (serial) at which the columns that may be static were
    // last brought up to date in px (keepCopy); 0 never. And per block, what
    // the excluded rectangle covered in that frame.
    uint32_t syncedAt = 0;
    // Per block: the serial of the copy that kept it as a row of the screen
    // the page never moved through (see pageRows_).
    std::vector<uint32_t> beyond;
    std::vector<uint8_t> excl;
  };
  // Static columns: a column of the screen that never shows the page (a side
  // pane of a chat window, the window's own edge, a page's empty margin) looks
  // the same in every frame. No pair of frames can tell its flat cells from
  // the page's, so they were left to the colour vote and to the plain fill,
  // which drew whatever flat thing a row passed under. Such a column is drawn
  // as a taller window would show it: its top as the topmost frame shows it,
  // its bottom as the bottommost frame does, and its own plain row between.
  // Watched per cell column over every placed pair, against the pixels of the
  // frame placed before (not the latest frame that stood still): the cells
  // that ever changed (each once), and whether the page's step ever brought
  // something to the column (a cell that changed, shows something other than
  // the first frame showed there, and shows what the cell a step away showed
  // before). A column out once is out for good. The steps the page made are
  // kept too: a page that repeats at every one of them (a table of equal rows
  // scrolled by whole rows) never changes at any place of the screen either,
  // and is told from a pane only by looking like itself a step away
  // (drawStaticColumns).
  void noteStatic(const FrameView& frame, int d, const FrameView* raw = nullptr);
  uint32_t printAt(const uint8_t* row, int c) const;
  // anchored: per block of a pinned part, 1 where its rules draw it at the image's top, 2 at its end.
  // fromFrames: per row of the image and cell (words per row), the cells a
  // frame wrote or three frames voted a plain colour for in the page's area;
  // empty when not needed. gaps: cells left for the plain fill after the overlays.
  void drawStaticColumns(const std::vector<uint8_t>& anchored, const std::vector<uint64_t>& fromFrames,
                         const std::vector<uint64_t>& gaps, std::vector<uint8_t>* drawnCols = nullptr);
  std::vector<int> staticCols_;         // the cell columns still static, ascending
  std::vector<uint8_t> isStatic_;       // the same per cell column
  std::vector<int> watchCols_;          // columns still watched for pane/arrival (static or persistent non-page pane)
  std::vector<uint8_t> isWatched_;      // the same per cell column
  std::vector<std::pair<int, int>> staticRuns_;  // staticCols_ as runs [first, past)
  std::vector<std::pair<int, int>> watchRuns_;   // watchCols_ as runs [first, past)
  std::vector<std::pair<int, int>> trackRuns_;   // watchRuns_ with the cell on either side: what is watched
  void staticRuns();
  std::vector<uint32_t> colChanged_;    // per cell column: its cells that ever changed
  std::vector<uint32_t> colArrived_;    // per cell column: count of cells the page's step brought to it
  std::vector<int> stepsSeen_;          // the distinct distances the page moved between placed frames (the first 16)
  std::vector<uint8_t> everChanged_;    // per frame row and cell: it changed in some placed pair
  std::vector<uint8_t> staticPx_;       // the last placed frame's pixels in the watched columns
  std::vector<uint8_t> pxChanged_;      // per pixel column: a pixel of it changed in some placed pair while watched
  std::vector<uint8_t> rowChanged_;     // per frame row: a watched pixel of it changed in the pair being placed
  std::vector<uint32_t> firstPrint_;    // per frame row and cell: a fingerprint of all the cell's pixels in the first frame
  std::vector<uint8_t> changedNow_;     // per block: a cell of a static column changed in the pair being placed
  std::vector<uint8_t> exclWas_;        // per block: under the excluded rectangle in the frame placed before
  // Cells (frame row, cell column) of static columns that changed in the last
  // moving pair where the page's step uncovered them, so nothing could tell
  // whether the page brought them: perhaps the page's, seen once.
  std::vector<std::pair<int, int>> freshCells_;
  int staticPairs_ = 0;                 // placed pairs counted
  bool staticOff_ = false;              // the whole view moved once: nothing is taken as static
  // Pixel-exact scrolling boundary right beside a static side pane: `pageCell`
  // is the first whole scrolling cell outside the pane (horizontal dilation
  // must not cross into it from the pane side), and when the pane's edge falls
  // inside a cell, `sharedCell` holds the scrolling sub-pixels [xFrom, xTo).
  struct PaneEdge {
    int sharedCell = -1;
    int xFrom = 0, xTo = 0;
    int pageCell = -1;
    int dir = 0;  // +1: right of a left pane, -1: left of a right pane
    bool dynamic = false;  // blocked non-static edge cell (e.g. terminal scroll mark)
    bool operator==(const PaneEdge&) const = default;
  };
  struct EdgeStrip {
    int cell = -1;
    long long origin = 0, count = 0;
    std::vector<uint8_t> px;   // count * cellPx * 4 bytes (BGRx)
    std::vector<uint8_t> lvl;  // 0 empty, 1 provisional, 2 verified
    void ensure(long long lo, long long hi, int cellPx);
  };
  bool columnRepeats(int x) const;
  std::vector<PaneEdge> computePaneEdges() const;
  void updateDynamicEdges(const FrameView& frame, int d, const std::vector<PaneEdge>& staticEdges,
                          const FrameView* raw);
  void paneNoCross(std::vector<uint8_t>& fromLeft, std::vector<uint8_t>& fromRight) const;
  void recordEdgeStrips(const FrameView& frame, int d, long long pos);
  EdgeStrip* edgeStripFor(int cell, bool create);
  const uint8_t* edgePixelAt(int cell, long long p) const;
  std::vector<PaneEdge> paneEdges_;
  std::vector<PaneEdge> dynamicEdges_;
  std::vector<EdgeStrip> edgeStrips_;
  void keepCopy(const FrameView& frame, const Signature& cur, FrameCopy& copy, long long pos, bool all, int fromRow);
  void placeFrame(const FrameView& frame, Signature& cur, const Signature* ref, int d, long long pos,
                  TrackResult& r);
  // Pinned parts that move again (#1538): a column that sticks beside the
  // page until its own column ends there, and then moves with the page. While
  // a part is where it was pinned, its picture (each cell's value and texture)
  // is kept. A part that no longer shows its picture there, but shows it some
  // rows away, no further than the page moved, has come loose: it is not
  // pinned any more (what it covered is the page's again, a footer under it),
  // and where it lies now is not the page either. It is followed from frame to
  // frame while its picture can be found, and pinned again where it stops at
  // its old place.
  struct Loose {
    int r0 = 0, r1 = 0, c0 = 0, c1 = 0;  // its blocks' rectangle where it was pinned
    std::vector<uint8_t> blocks;         // its blocks within that rectangle
    std::vector<int> ys, cs;             // its textured cells: frame row and cell where it was pinned
    std::vector<uint16_t> values;        // and their values
    int shift = 0;                       // rows it lies below its pinned place now; negative above
    int stillAnchor = 0;                 // shift where it last stayed put while the page scrolled
    int stillSteps = 0;                  // consecutive moving steps within 1 row of stillAnchor
    int stillScroll = 0;                 // net page rows scrolled while it stood at stillAnchor
  };
  void followPinned(const Signature& cur, const Signature& ref, int d);
  bool hiddenAt(const Loose& part, int y, int c) const;
  double looseShare(const Loose& part, const Signature& cur, int s, double floor, int* compared) const;
  int findLoose(const Loose& part, const Signature& cur, int prefer, int lo, int hi) const;
  void markLoose(const Loose& part);
  int pinnedGroups(const std::vector<uint8_t>& mask, std::vector<int>& groupOf) const;
  std::vector<uint16_t> pinPic_;   // per frame row and cell: what a pinned block showed where it was pinned
  std::vector<uint8_t> pinTex_;    // 1 where that cell was textured
  std::vector<uint32_t> picAt_;    // per block: the placed frame (serial) whose picture pinPic_ holds; 0 none
  std::vector<Loose> loose_;
  std::vector<Loose> releasedPics_;  // the pictures of parts that came loose, for finish() (at most kKeptPictures)
  std::vector<uint8_t> ghost_;     // per block: a loose part lies over it in the latest placed frame
  bool viewMoved_ = false;          // the frame being placed: the whole view moved (followPinned)
  int viewRun_ = 0, viewRunFrames_ = 0;  // the way the whole view last moved (-1, 1; 0 none), and frames since
  std::vector<uint32_t> proofAt_;  // per block: the latest placed frame (serial) in which a pair proved the page there
  std::vector<uint32_t> textAt_;   // per block: the latest placed frame (serial) in which text there moved with the page
  std::vector<uint16_t> textOn_;   // per block: the plain colour that text stood on
  std::vector<uint8_t> released_;  // per block: where a part that came loose was pinned (drawn once by finish)
  std::vector<uint64_t> followArea_;  // followPinned: the page's area as the last placed frame left it (words per block row)
  std::vector<uint8_t> ghostPrev_;     // followPinned: where loose parts lay in the last placed frame
  long long extentLo0_ = 0, extentHi0_ = 0;  // the image's extent before the last placed frame (compose)
  int pageBgBin_ = -1;             // the colour bin most often behind text that moved with the page; -1 none yet
  bool pageBackgroundBin(int bin) const;
  // Active page background when a page changes colour partway down (#3657):
  // the active colour stays while moving text or moving rows' plain background
  // still show it. Once the page scrolls past it with none, a new colour takes
  // over only if it reaches both side edges of the scrolling area on moving
  // rows (missEdge_), so centered cards and panels never replace the page's
  // background. modeCount tracks the majority shade within each near-colour
  // bucket.
  bool pageSwitched_ = false;
  uint32_t activeBgColour_ = 0;
  unsigned activeBgCell_ = 0;
  int activeBgMissRows_ = 0;
  struct MissedBg {
    uint32_t colour = 0;
    int count = 0;
    int modeCount = 0;
  };
  std::array<MissedBg, 16> missBg_{};
  int missBgAll_ = 0;
  std::array<MissedBg, 16> missEdge_{};
  int missEdgeAll_ = 0;
  // The page's own background as a colour, not a brightness: in a dark window
  // a title bar, a pane, a box and the desktop under the window's edge are as
  // bright as the page and of other colours. The colours seen behind the text
  // that moved with the page (learn), the commonest kept with their counts
  // (when all are in use the rarest gives way), and all that were counted.
  struct SeenColour {
    uint32_t colour = 0;
    uint64_t count = 0;
  };
  std::array<SeenColour, 16> behindColours_{};
  uint64_t behindColourAll_ = 0;
  size_t behindColourLast_ = 0;
  void noteBehindColour(uint32_t colour);
  // The first screen's commonest colour, or one behind an eighth or more of
  // the text that moved with the page so far.
  bool pageBackgroundColour(uint32_t colour) const;
  // Per block row of the screen: it is not the same in every frame (two cells
  // or more looked otherwise than the placed frame before showed them at the
  // same place, while the page moved). The rows above the first and under the
  // last such row never show the page: a title bar, an input bar, the
  // window's edge, the desktop beside it. Their plain cells are not in the
  // page's area (flushPending), the topmost and the bottommost frame keep
  // them whole (keepCopy), and finish() draws what no frame's votes settled
  // there as those screens show it.
  std::vector<uint8_t> pageRows_;
  // Per block row: only the page's own background colour counts as a plain vote there.
  void strictRows(std::vector<uint8_t>& out, int* first = nullptr, int* last = nullptr) const;
  // Per cell column: non-scrolling side column holding interior pinned and
  // wandering/changing blocks (e.g. a sticky slideshow or moving side advert).
  void changingSideCols(std::vector<uint8_t>& out) const;
  // The excluded rectangle per block as it lay when last_ was taken (a moved bar
  // uncovers cells that then differ from that frame without the screen changing).
  std::vector<uint8_t> exclRef_;
  // The rows of blocks a lit row covers in this frame and in last_, while they are left
  // out of the comparison (leaveOutRowInFront); empty otherwise.
  std::vector<uint8_t> front_[2];
  bool inFront(const Signature& sig, int y) const {
    const std::vector<uint8_t>& rows = front_[&sig == last_.get()];
    return !rows.empty() && rows[size_t(std::min(y / opts_.blockRows, blockRowCount_ - 1))];
  }

  TrackerCanvas& canvas_;
  TrackerOptions opts_;
  TrackState state_ = TrackState::Waiting;
  TrackTotals totals_;
  bool hasFrame_ = false, finished_ = false, capped_ = false;
  int width_ = 0, height_ = 0;
  int cells_ = 0, cellLo_ = 0, cellHi_ = 0;  // cells, and the compared ones [cellLo_, cellHi_)
  int bandTol_ = 0;
  int blockRowCount_ = 0;
  std::unique_ptr<Signature> last_;           // the last placed frame's signatures
  std::unique_ptr<Signature> work_;           // the incoming frame's
  // The immediately preceding incoming frame's signature and its page position
  // (placed, still, or a strong candidate refused only by contradiction /
  // unexplained tiles): proves live changing content across consecutive frames
  // (#1537). When prevIsLast_ is true, last_ already holds that frame.
  std::unique_ptr<Signature> prev_;
  long long prevPos_ = 0;
  bool prevIsLast_ = false, prevHasPos_ = false, prevViewMoved_ = false;
  // prev_'s place is known (placed, standing still) or was found in the image,
  // not a pair's guess while lost (#1795).
  bool prevPlaceKnown_ = false;
  // prev_ holds a tentative recovery, never evidence for dynamic content.
  bool pendingRecovery_ = false;
  long long lastPos_ = 0;
  long long top_ = 0, bottom_ = 0;            // extent written
  // Expectation: the last movement per frame, and the hints since the last
  // placed frame.
  double velocity_ = 0;
  int lastMove_ = 0;  // the last placed movement, kept through frames that did not move
  int framesSincePlaced_ = 0;
  long long hintSum_ = 0, hintUnc_ = 0;
  bool hintKnown_ = false;
  int skipRun_ = 0;
  // The time of this frame and of the last one placed or taken as still (-1: none).
  long long frameAt_ = -1, settledAt_ = -1;
  // The skip run lasted long enough to be Lost (lostAfterSkips, lostAfterMs).
  bool skipRunLost() const;
  TrackResult place(const FrameView&, TrackerHint, long long atMs, bool mayWait);
  // The blank rows a frame begins or ends with (without a header or footer that
  // stays), their colour, and the drawn row next to them.
  struct Blank {
    int rows = 0, edge = 0;
    uint16_t cell = 0;
    uint32_t sample = 0;
  };
  bool blankRow(const Signature&, int y, const Blank&) const;
  bool rowStays(const Signature&, const Signature&, int y) const;  // side margins aside
  Blank blankAt(const Signature& cur, const Signature& ref, bool bottom) const;
  // Another view's rows that look like those next to a frame's blank part: how
  // many blank rows they have beside them there (the most, where they repeat).
  struct BlankSeen {
    int rows = 0;
    bool cut = false;       // blank up to the view's end
    bool sameRow = false;   // they also stand where the frame has them
  };
  BlankSeen blankSeen(const Signature& view, const Signature& of, const Blank&, bool bottom) const;
  bool looksHalfDrawn(const Signature& cur);
  bool showsWaitingBlank(const Signature& cur) const;
  // SkipReason::HalfDrawn: the pixels of the frame that waits for the next one
  // (empty: none), its blank parts at the top and at the bottom, the last such
  // frame's signatures, whether it was placed in the end, and when the first
  // of those in a row came (-1: none).
  std::vector<uint8_t> waiting_;
  Blank waitingBlank_[2];
  std::unique_ptr<Signature> waitingSig_;
  bool waitingOffered_ = false;
  long long waitingSince_ = -1;
  std::optional<TrackResult> waited_;
  // The pinned mask, per block: steps it stayed, steps it moved, pinned.
  std::vector<uint8_t> stayed_, wandering_, everWandering_, pinned_, closed_, stillNow_;
  // Page position span [min, max] seen while wandering_ > 0, so an in-page
  // playing video scrolled slowly or back and forth through the page's area
  // cannot build up pinning evidence until the page actually moves a full
  // frame height across it (#1537).
  std::vector<long long> wanderingMinPos_, wanderingMaxPos_, wanderingEdgePos_;
  // Whether the current wandering_ episode overlapped a confirmed scrolling
  // page column (remembered until wandering_ resets so margin edges of a
  // full-width in-page video keep page membership as the video scrolls past),
  // and consecutive learn() steps a wandering block sat directly beside
  // cleanly moving text (stationary edge -> fixed floating overlay, not page).
  std::vector<uint8_t> wanderingPage_, wanderingEdge_;
  // Blocks that have shown textured motion with the page (`move >= 3`), never
  // expiring while scrolling back and forth over an in-page video (#1537).
  std::vector<uint8_t> pageMoved_;
  // Best single-frame snapshot written for each dynamic page region (#1537).
  struct DynSnap {
    long long p0 = 0, p1 = 0;
    int k0 = 0, k1 = 0;
    long long coveredCells = 0;
    uint8_t settledCount = 0;
    std::vector<uint16_t> bands;  // saved band values over [p0, p1) x [k0, k1]
  };
  bool hasDyn_ = false;
  // Where on the screen the edge of a see-through bar lies that changes the page
  // under it, for each band at the top and at the bottom (watchVeils()): after
  // row lo - 1 and up to row hi. It is sure once it stayed there while the page
  // went on.
  struct Veil {
    int lo = 0, hi = 0;
    long long minPos = 0, maxPos = 0;
    int fits = 0;
    bool moved = false;
    // The rows of the screen where the change's end was in the last two frames.
    int innerFrom = -1, innerTo = 1 << 30;
    bool sure() const { return fits >= 3 && maxPos - minPos >= 24; }
  };
  std::vector<Veil> veils_;
  // The bars those bands make up, for each band at the top and at the bottom:
  // the place all of them allow, hi 0 for none.
  struct Bar {
    int lo = 0, hi = 0;
    bool sure = false;
  };
  std::vector<Bar> bars_;
  std::vector<uint8_t> barKnown_;  // that there was a sure one
  static constexpr int kBarLine = 4;  // rows a bar's own line may take beyond its edge
  // The frame the capture started with, and how far it went since.
  struct Start {
    long long pos = 0, low = 0, high = 0;
    std::vector<uint8_t> pixels;
    std::vector<uint16_t> bands;     // per row: the band values, then their texture
    std::vector<uint64_t> excluded;  // exclWords_ then
    static constexpr uint16_t kNever = 0xffff;
    std::vector<uint16_t> wrote;  // per cell: the row of the screen a later frame proved it on
  } start_;
  // Changes of the page that wait until it is known whether a bar made them: the
  // page row, the band and whether the bar is the one at the foot, with the hits.
  std::map<std::tuple<long long, int, bool>, int> heldHits_;
  std::vector<DynSnap> dynSnaps_;
  // Colours behind the text that moved with the page, by bin, over every pair learned from.
  std::array<uint64_t, 256> behindSeen_{};
  // What a placed frame does not offer the image: pinned or stood still in
  // the last pair, closed and widened.
  std::vector<uint8_t> blocked_;
  // Consecutive moving steps a thin 1-2 px stationary rule stayed put, and the
  // blocks held back for such rules across frames and finish() (#3862).
  std::vector<uint8_t> thinStayed_;
  std::vector<uint8_t> weakHold_;
  // Band boundaries in cells; and per row of the frame, the bands and cells
  // that vote (not pinned, not standing still since the last placed frame).
  std::vector<int> bandLo_;
  std::vector<uint16_t> bandIncl_, cellIncl_;
  // For the reference frame (last_, at lastPos_): bandIncl_ and cellIncl_ with
  // page bands already recognized as dynamic (#1537) masked out.
  std::vector<uint16_t> refBandIncl_, refCellIncl_;
  // The closed mask as 16-bit lanes: per block row, per cell and per band;
  // the excluded rectangle is in them too.
  std::vector<uint16_t> closed16_, bandPinned16_;
  // The excluded rectangle: as given, per block, as words per block row, and
  // the frame rows it leaves [effTop_, effBottom_) (rows it covers across the
  // whole width at the top and the bottom are not).
  TrackerRect excludedRect_;
  std::vector<uint8_t> excl_;
  std::vector<uint16_t> exclLane16_;
  std::vector<uint64_t> exclWords_;
  int effTop_ = 0, effBottom_ = 0;
  void applyExcluded();
  void refreshLanes();
  // Rows of the incoming frame [0, y) that show something outside what is pinned.
  std::vector<int> texturedRows_;
  // Per tile of the incoming frame: its textured band lanes outside what is
  // pinned, and those of them that stood still since the last placed frame.
  std::vector<uint16_t> texTile_, stillTile_, texCellTile_;
  // The incoming frame's rows the coarse look compares, spread over it.
  std::vector<int> anchors_;
  // Copies of the topmost and the bottommost placed frames, for what is
  // pinned; the first screen's most common colour.
  FrameCopy topCopy_, bottomCopy_;
  uint32_t pageColour_ = 0;
  unsigned pageCell_ = 0;  // its cell value
  int learnedSteps_ = 0;
  // Placed frames' rows with cells seen once, waiting (their pixels, their
  // bands and texture, and which cells): for the next pair, and while the
  // mask is young for it to learn what is pinned; and the rows the cap allows.
  struct PendingEdge {
    int cell = -1;
    std::vector<int> rows;
    std::vector<uint8_t> px;  // rows.size() * cellPx * 4 bytes, captured when excl_/ghost_ were clear
  };
  struct Pending {
    long long pos = 0;
    std::vector<int> rows;
    std::vector<uint8_t> pixels;
    std::vector<uint16_t> bands;
    std::vector<uint64_t> open;
    std::vector<uint64_t> plain;   // of those, the plain ones (a vote, not a write)
    std::vector<uint16_t> cells;   // the row's cell values (the signature's)
    std::vector<uint64_t> passed;  // cells whose place on the screen showed something else in the next frame, the page moved
    std::vector<PendingEdge> edges;  // shared-cell pixels captured directly at compose time
  };
  std::vector<Pending> pending_, spare_;  // spare_: flushed, their buffers kept for reuse
  // Cells c to e of page row `pos` that one frame showed at row `y` of the
  // screen, outside the page's area: their pixels are in the image, and
  // finish() takes them where it has nothing better (#3177).
  struct SeenOnce {
    long long pos = 0;
    int y = 0, c = 0, e = 0;
  };
  std::vector<SeenOnce> seenOnce_;
  void narrowPending(Pending& p, const std::vector<uint64_t>& blocked, const Signature& cur, long long pos) const;
  long long allowLo_ = 0, allowHi_ = 0;
  std::vector<uint64_t> gave_;  // per row of the last placed frame, as words: the cells it wrote as proved
  void fillDynamic(const Pending& last, const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area);
  void clearVeil(const FrameView& f, const std::vector<uint64_t>& blocked, const std::vector<uint64_t>& area);
  uint32_t frameSerial_ = 0;  // placed frames, counted from 1
  std::unique_ptr<Store> store_;
};

}  // namespace putgd::scroll
