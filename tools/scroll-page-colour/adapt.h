#pragma once
#include <cstdint>
#include <cstdlib>
#include <vector>
struct Step { int status; long long pos; bool lost; };
struct End { long long top, bottom; int skipped, warned; long long filled; std::vector<uint8_t> px; };
struct Tracker { virtual ~Tracker() = default; virtual Step add(const uint8_t*, int w, int h, bool known, int moved, long long at) = 0; virtual End finish() = 0; };
Tracker* makeA(int w); Tracker* makeB(int w);
