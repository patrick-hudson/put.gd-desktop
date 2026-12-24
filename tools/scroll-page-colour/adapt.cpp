// one version of the tracker behind plain functions; built once per version with -Dputgd=<name> -DV=<letter>
#include "core/ScrollTracker.h"
#include "adapt.h"
using namespace putgd::scroll;
namespace { struct Run final : Tracker { MemoryCanvas c; ScrollTracker t; explicit Run(int w) : c(w), t(c, [] { TrackerOptions o; o.maxOutputRows = 60000; return o; }()) {}
  Step add(const uint8_t* d, int w, int h, bool known, int moved, long long at) override { TrackerHint q; if (known) { q.known = true; q.offset = moved; q.uncertainty = int(0.35 * std::abs(moved)) + 4; q.driven = true; }
    const auto r = t.addFrame({d, w, h, w * 4}, q, at); return {int(r.status), r.position, r.state == TrackState::Lost}; }
  End finish() override { const auto e = t.finish(); return {e.top, e.bottom, e.skipped, e.mismatched, e.filledCells, c.image(e.top, e.bottom)}; } }; }
#define CAT2(a, b) a##b
#define CAT(a, b) CAT2(a, b)
Tracker* CAT(make, V)(int w) { return new Run(w); }
