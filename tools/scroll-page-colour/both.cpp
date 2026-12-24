// both NAME LIST REFDIR STRIDE [OUTDIR]: one recording through two versions, by hand and with a driver's hints. Where the pictures differ
// the recorded frames say which is right: the page's own pixel is there in every placed frame that shows its row, a bar's only while under the bar.
// A frame says nothing about the page where something stands still on the screen (a side menu shows the same grey at every row): what is textured and
// stays in place while the page moves, and the flat blocks joined to it. Rows no frame shows otherwise are "covered": there the picture should be
// plain, so what counts as damage is each cell that differs from the one 8 rows above it.
#include "adapt.h"
#include <QImage>
#include <QString>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
static bool like(const uint8_t* a, const uint8_t* b) { int s = 0; for (int k = 0; k < 32; ++k) if (k % 4 != 3) s += std::abs(a[k] - b[k]); return s <= 24 * 6; }
struct Still { int bw = 0, bh = 0; std::vector<uint8_t> on;
  void find(const QImage& was, const QImage& now, int moved) { const int W = now.width(), H = now.height(); bw = W / 8; bh = H / 8; on.assign(size_t(bw) * bh, 0); if (!moved) return;
    const auto block = [&](const QImage& m, int x, int y, const QImage& o, int ox, int oy) { if (oy < 0 || oy + 8 > H) return false; for (int r = 0; r < 8; r += 1) { const uint8_t *p = m.constScanLine(y + r) + x * 4, *q = o.constScanLine(oy + r) + ox * 4; for (int k = 0; k < 32; ++k) if (k % 4 != 3 && std::abs(p[k] - q[k]) > 6) return false; } return true; };
    const auto flat = [&](const QImage& m, int x, int y) { const uint8_t* f = m.constScanLine(y) + x * 4; for (int r = 0; r < 8; ++r) { const uint8_t* p = m.constScanLine(y + r) + x * 4; for (int k = 0; k < 32; ++k) if (k % 4 != 3 && std::abs(p[k] - f[k % 4]) > 6) return false; } return true; };
    std::vector<uint8_t> fl(on.size()); std::vector<int> todo; for (int r = 0; r < bh; ++r) for (int c = 0; c < bw; ++c) { const size_t i = size_t(r) * bw + c; const bool same = block(now, c * 8, r * 8, was, c * 8, r * 8); if (flat(now, c * 8, r * 8)) { fl[i] = same; continue; } if (same && !block(now, c * 8, r * 8, was, c * 8, r * 8 + moved)) { on[i] = 1; todo.push_back(int(i)); } }
    const auto px = [&](int i) { return now.constScanLine(i / bw * 8) + i % bw * 32; };
    while (!todo.empty()) { const int i = todo.back(); todo.pop_back(); const int r = i / bw, c = i % bw, nb[4] = {r ? i - bw : -1, r + 1 < bh ? i + bw : -1, c ? i - 1 : -1, c + 1 < bw ? i + 1 : -1};
      for (int k : nb) { if (k < 0 || on[size_t(k)] || !fl[size_t(k)]) continue; if (fl[size_t(i)]) { const uint8_t *p = px(i), *q = px(k); if (std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) > 6) continue; } on[size_t(k)] = 1; todo.push_back(k); } } } };
int main(int n, char** a) {
  std::ifstream in(a[2]), ref(std::string(a[3]) + "/" + a[1]); const int stride = atoi(a[4]); std::string line; std::vector<std::pair<std::string, long long>> fr; std::vector<std::pair<bool, long long>> tr;
  for (int i = 0; std::getline(in, line); ++i) { long long at = i * 100LL; if (const size_t tab = line.find('\t'); tab != std::string::npos) { at = atoll(line.c_str() + tab + 1); line = line.substr(0, tab); }
    int st = -1; long long pos = 0; std::string l; if (std::getline(ref, l)) std::sscanf(l.c_str(), "%d %lld", &st, &pos); if (i % stride) continue; fr.push_back({line, at}); tr.push_back({st == 0 || st == 1, pos}); }
  std::unique_ptr<Tracker> t[2][2]; std::vector<Step> steps[2][2]; int W = 0, H = 0; long long was = 0; int lost[2][2] = {};
  const auto load = [&](size_t i) { return QImage(QString::fromStdString(fr[i].first)).convertToFormat(QImage::Format_RGB32); };
  for (size_t i = 0; i < fr.size(); ++i) { const QImage im = load(i); if (im.isNull()) { printf("%s ERROR\n", a[1]); return 1; } W = im.width(); H = im.height();
    const int moved = tr[i].first ? int(tr[i].second - was) : 0; if (tr[i].first) was = tr[i].second;
    for (int k = 0; k < 2; ++k) for (int v = 0; v < 2; ++v) { if (!t[k][v]) t[k][v].reset(v ? makeB(W) : makeA(W)); steps[k][v].push_back(t[k][v]->add(im.constBits(), W, H, k && i && tr[i].first, moved, fr[i].second)); lost[k][v] += steps[k][v].back().lost; } }
  for (int k = 0; k < 2; ++k) { End e[2] = {t[k][0]->finish(), t[k][1]->finish()}; int other = 0; for (size_t i = 0; i < fr.size(); ++i) other += steps[k][0][i].status != steps[k][1][i].status || steps[k][0][i].pos != steps[k][1][i].pos;
    printf("%s x%d %s frames %zu height %lld %lld skipped %d %d lost %d %d warned %d %d placedOther %d ", a[1], stride, k ? "hint" : "hand", fr.size(), e[0].bottom - e[0].top, e[1].bottom - e[1].top, e[0].skipped, e[1].skipped, lost[k][0], lost[k][1], e[0].warned, e[1].warned, other);
    const long long lo = std::max(e[0].top, e[1].top), hi = std::min(e[0].bottom, e[1].bottom); struct Cell { long long p; int c; int s[2]; int seen; }; std::vector<Cell> d; std::vector<size_t> at(size_t(hi - lo) + 1, 0);
    for (long long p = lo; p < hi; ++p) { at[size_t(p - lo)] = d.size(); for (int c = 0; (c + 1) * 8 <= W; ++c) if (!like(&e[0].px[(size_t(p - e[0].top) * W + c * 8) * 4], &e[1].px[(size_t(p - e[1].top) * W + c * 8) * 4])) d.push_back({p, c, {0, 0}, 0}); } at.back() = d.size();
    int better = 0, worse = 0, even = 0, covered = 0, patch[2] = {}; if (!d.empty()) { QImage last; long long lastPos = 0; Still still; for (size_t i = 0; i < fr.size(); ++i) { if (steps[k][1][i].status != 0) continue; const long long pos = steps[k][1][i].pos; if (pos + H <= d.front().p - 2 * H || pos > d.back().p + 2 * H) continue; const QImage im = load(i);
        if (last.isNull()) { last = im; lastPos = pos; continue; } if (pos != lastPos) still.find(last, im, int(pos - lastPos)); last = im; lastPos = pos; if (still.on.empty()) continue;
        for (long long p = std::max(lo, pos); p < std::min(hi, pos + H); ++p) for (size_t x = at[size_t(p - lo)]; x < at[size_t(p - lo) + 1]; ++x) { const int br = int(p - pos) / 8; if (br >= still.bh || d[x].c >= still.bw || still.on[size_t(br) * still.bw + d[x].c]) continue; ++d[x].seen; const uint8_t* f = im.constScanLine(int(p - pos)) + d[x].c * 32; for (int v = 0; v < 2; ++v) d[x].s[v] += like(f, &e[v].px[(size_t(p - e[v].top) * W + d[x].c * 8) * 4]); } }
      for (const Cell& x : d) { if (x.seen) { (x.s[1] > x.s[0] ? better : x.s[1] < x.s[0] ? worse : even)++; continue; } ++covered; for (int v = 0; v < 2; ++v) if (x.p - 8 >= e[v].top) patch[v] += !like(&e[v].px[(size_t(x.p - e[v].top) * W + x.c * 8) * 4], &e[v].px[(size_t(x.p - 8 - e[v].top) * W + x.c * 8) * 4]); } }
    printf("differ %zu better %d worse %d even %d covered %d patchy %d %d", d.size(), better, worse, even, covered, patch[0], patch[1]); if (!d.empty()) printf(" rows %lld-%lld", d.front().p - e[0].top, d.back().p - e[0].top); puts("");
    if (n > 5 && !d.empty()) for (int v = 0; v < 2; ++v) QImage(e[v].px.data(), W, int(e[v].bottom - e[v].top), W * 4, QImage::Format_RGB32).save(QString("%1/%2-x%3-%4-%5.png").arg(a[5]).arg(a[1]).arg(stride).arg(k ? "hint" : "hand").arg(v ? "b" : "a")); }
}
