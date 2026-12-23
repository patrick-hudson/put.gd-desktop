// scenes PART PARTS [DUMPDIR NAME]: drawn pages under drawn bars, banners, boxes and chat buttons, through two versions.
// Every page pixel is known, so a wrong cell is a wrong cell: one line per scene and one total per kind.
#include "adapt.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
using Px = uint32_t; constexpr int W = 800, H = 600;
struct Pic { int w, h; std::vector<Px> p; Pic(int W_, int H_, Px c) : w(W_), h(H_), p(size_t(W_) * H_, c) {} void rect(int x, int y, int a, int b, Px c) { for (int j = std::max(0, y); j < std::min(h, y + b); ++j) for (int i = std::max(0, x); i < std::min(w, x + a); ++i) p[size_t(j) * w + i] = c; } };
constexpr Px grey(int v) { return 0xff000000u | Px(v * 0x10101); }
static void text(Pic& t, std::mt19937& r, int x, int y, int w, int size, Px c) { for (int at = x; at < x + w;) { const int word = 2 + r() % 7; for (int k = 0; k < word && at < x + w; ++k, at += size * 6 / 10) { const int s = r() % 7; t.rect(at, y + (s & 1 ? size / 4 : 0), std::max(1, size / 8), size * 3 / 4 - (s & 1 ? size / 4 : 0), c); if (s != 2) t.rect(at, y + size / 4 + int(r() % 3) * size / 4, size * 4 / 10, std::max(1, size / 8), c); if (s > 3) t.rect(at + size * 3 / 10, y + size / 4, std::max(1, size / 8), size / 2, c); } at += size * 6 / 10; } }
static void photo(Pic& t, std::mt19937& r, int x, int y, int w, int h, Px base, bool words) { t.rect(x, y, w, h, base); if (words) { text(t, r, x + 20, y + 20, w - 60, 24, grey(240)); for (int l = 0; l < (h - 90) / 26; ++l) text(t, r, x + 20, y + 60 + 26 * l, w - 50, 14, grey(220)); } else for (int k = 0; k < w * h / 900; ++k) t.rect(x + r() % std::max(1, w - 30), y + r() % std::max(1, h - 20), 4 + r() % 30, 3 + r() % 20, 0xff000000u | (r() & 0xffffff)); }
struct Part { Px bg; int rows; int kind; };   // kind 0 text, 1 text and dark cards with text, 2 text and photos
static Pic page(const std::vector<Part>& parts, unsigned seed, Px card) { int h = 0; for (auto& q : parts) h += q.rows; Pic t(W, h, 0); std::mt19937 r(seed); int y0 = 0;
  for (auto& q : parts) { t.rect(0, y0, W, q.rows, q.bg); const Px ink = (q.bg & 255) > 128 ? grey(25) : grey(235); int y = y0 + 40; while (y < y0 + q.rows - 60) { text(t, r, 80, y, 200 + r() % 300, 30, ink); y += 50; const int lines = 2 + r() % 5; for (int l = 0; l < lines && y < y0 + q.rows - 30; ++l, y += 24) text(t, r, 80, y, 400 + r() % 220, 15, ink); y += 30;
      if (q.kind && y < y0 + q.rows - 330) { const int ph = 180 + r() % 120; if (q.kind == 1) photo(t, r, 80, y, 640, ph, card, true); else for (int k = 0; k < 2; ++k) photo(t, r, 80 + k * 330, y, 310, ph, 0xff000000u | (r() & 0x7f7f7f), false); y += ph + 40; } else y += r() % 90; } y0 += q.rows; } return t; }
struct Over { Pic pic; int x, y, from, to; };
int main(int n, char** a) {
  const int part = n > 1 ? atoi(a[1]) : 0, parts = n > 2 ? atoi(a[2]) : 1; const std::string want = n > 4 ? a[4] : ""; int at = 0;
  const Px WH = grey(255), BK = grey(0), DK = grey(24), NV = 0xff0d1738, CR = 0xfffffdfa, LG = grey(245), TL = 0xff1a6b70;
  const std::map<std::string, std::vector<Part>> pages = { {"white", {{WH, 5000, 0}}}, {"whitecards", {{WH, 5000, 1}}}, {"whitephotos", {{WH, 5000, 2}}}, {"black", {{BK, 5000, 0}}}, {"blackcards", {{BK, 5000, 1}}}, {"w-b", {{WH, 2200, 0}, {BK, 3000, 0}}}, {"b-w", {{BK, 2200, 0}, {WH, 3000, 0}}}, {"w-b-w", {{WH, 1800, 2}, {BK, 1500, 2}, {WH, 1800, 2}}}, {"w-navy", {{WH, 2200, 1}, {NV, 3000, 0}}}, {"w-grey-w", {{WH, 1800, 0}, {LG, 1500, 0}, {WH, 1800, 0}}} };
  const std::map<std::string, Px> tones = {{"white", WH}, {"black", BK}, {"dark", DK}, {"navy", NV}, {"cream", CR}, {"teal", TL}};
  const std::map<std::string, std::vector<int>> speeds = {{"slow", {23, 31, 27, 36}}, {"mid", {90, 71, 104, 83}}, {"fast", {260, 235, 281}}, {"mixed", {12, 60, 140, 33, 210, 8, 95}}};
  const char* kinds[] = {"banner", "bannerlate", "bannergone", "box", "boxlate", "pill", "header", "headerbanner", "headerpill", "side", "softbox", "softboxlate", "softbanner"};
  for (const char* kind : kinds) for (auto& [tone, col] : tones) for (auto& [pn, ps] : pages) for (auto& [sn, st] : speeds) {
    if (at++ % parts != part) continue; const std::string name = std::string(kind) + "-" + tone + "-" + pn + "-" + sn; if (!want.empty() && name != want) continue;
    const unsigned seed = 1 + std::hash<std::string>{}(pn + sn) % 1000; const Pic pg = page(ps, seed, col); std::mt19937 r(seed + 7); const Px ink = (col & 255) > 128 ? grey(30) : grey(230); std::vector<Over> ov; const std::string k = kind; int foot = 0, head = 0;
    const auto bar = [&](int h, bool top) { Pic b(W, h, col); text(b, r, 60, h / 2 - 8, 300, 14, ink); if (h > 90) for (int l = 0; l < 3; ++l) text(b, r, 60, 18 + 20 * l, 420, 13, ink); b.rect(620, h / 2 - 16, 120, 32, 0xff3366cc); text(b, r, 636, h / 2 - 7, 80, 13, WH); b.rect(0, top ? h - 1 : 0, W, 1, (col & 255) > 128 ? grey(215) : grey(60)); return b; };
    const auto box = [&](int w, int h) { Pic b(w, h, col); for (int l = 0; l < h / 26 - 2; ++l) text(b, r, 18, 14 + 24 * l, w - 40, 14, ink); if (h > 100) b.rect(18, h - 44, w - 36, 30, 0xff3366cc); b.rect(0, 0, w, 1, grey(130)); b.rect(0, h - 1, w, 1, grey(130)); b.rect(0, 0, 1, h, grey(130)); b.rect(w - 1, 0, 1, h, grey(130)); return b; };
    const int late = pg.h * 2 / 5; const int forever = 1 << 30;
    if (k == "banner" || k == "headerbanner") { ov.push_back({bar(130, false), 0, H - 130, 0, forever}); foot = 130; }
    if (k == "bannerlate") { ov.push_back({bar(130, false), 0, H - 130, late, forever}); foot = 130; }
    if (k == "bannergone") ov.push_back({bar(130, false), 0, H - 130, 0, late});
    if (k == "box") { ov.push_back({box(300, 200), 20, H - 220, 0, forever}); foot = 220; } if (k == "boxlate") { ov.push_back({box(300, 200), 20, H - 220, late, forever}); foot = 220; }
    if (k == "pill" || k == "headerpill") { Pic b(110, 34, col); text(b, r, 22, 10, 70, 13, ink); ov.push_back({b, W - 130, H - 54, 0, forever}); foot = 54; }
    if (k.rfind("header", 0) == 0) { ov.push_back({bar(60, true), 0, 0, 0, forever}); head = 60; }
    if (k == "softbox" || k == "softboxlate") { Pic b = box(300, 200); b.rect(0, 0, 300, 1, col); b.rect(0, 199, 300, 1, col); b.rect(0, 0, 1, 200, col); b.rect(299, 0, 1, 200, col); ov.push_back({b, 20, H - 220, k == "softbox" ? 0 : late, forever}); foot = 220; }
    if (k == "softbanner") { Pic b = bar(130, false); b.rect(0, 0, W, 1, col); ov.push_back({b, 0, H - 130, 0, forever}); foot = 130; }
    if (k == "side") { Pic b(60, H, col); for (int l = 0; l < 8; ++l) b.rect(18, 30 + 60 * l, 24, 24, ink); ov.push_back({b, 0, 0, 0, forever}); }
    std::unique_ptr<Tracker> t[2]{std::unique_ptr<Tracker>(makeA(W)), std::unique_ptr<Tracker>(makeB(W))}; std::vector<Px> f(size_t(W) * H); int y = 0; int skipped[2] = {};
    for (int i = 0;; ++i) { std::copy_n(&pg.p[size_t(y) * W], f.size(), f.begin()); for (auto& o : ov) if (y >= o.from && y < o.to) for (int j = 0; j < o.pic.h; ++j) std::copy_n(&o.pic.p[size_t(j) * o.pic.w], o.pic.w, &f[size_t(o.y + j) * W + o.x]);
      for (int v = 0; v < 2; ++v) skipped[v] += t[v]->add(reinterpret_cast<const uint8_t*>(f.data()), W, H, false, 0, i * 100LL).status == 2; if (y + H >= pg.h) break; y = std::min(pg.h - H, y + st[size_t(i) % st.size()]); }
    int bad[2] = {}; long long hh[2]; for (int v = 0; v < 2; ++v) { const End e = t[v]->finish(); hh[v] = e.bottom - e.top; const Px* q = reinterpret_cast<const Px*>(e.px.data());
      for (long long row = head; row < std::min<long long>(hh[v], pg.h) - foot; ++row) for (int c = k == "side" ? 8 : 0; c < W / 8; ++c) { bool d = false; for (int x = 0; x < 8 && !d; ++x) { const Px u = q[row * W + c * 8 + x], z = pg.p[size_t(row) * W + c * 8 + x]; for (int s = 0; s < 24; s += 8) d |= std::abs(int(u >> s & 255) - int(z >> s & 255)) > 24; } bad[v] += d; }
      if (!want.empty()) { FILE* o = fopen((std::string(a[3]) + "/" + name + (v ? "-b.ppm" : "-a.ppm")).c_str(), "wb"); fprintf(o, "P6 %d %lld 255\n", W, hh[v]); for (long long z = 0; z < hh[v] * W; ++z) { const uint8_t c[3] = {uint8_t(q[z] >> 16), uint8_t(q[z] >> 8), uint8_t(q[z])}; fwrite(c, 1, 3, o); } fclose(o); } }
    const bool whole = hh[0] == pg.h && hh[1] == pg.h; const int gap = 40;
    printf("%s %s height %lld %lld of %d skipped %d %d wrong %d %d\n", bad[1] > bad[0] + gap ? "WORSE" : bad[0] > bad[1] + gap ? "better" : "same", name.c_str(), hh[0], hh[1], pg.h, skipped[0], skipped[1], bad[0], bad[1]); (void)whole;
  }
}
