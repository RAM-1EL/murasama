// Diagnostic (--mgr_cut_census=true): what Blade Mode's mesh cutting costs.
//
// Test U (2026-12-15): the 20-30 fps drops when cutting a character (few draws) came from one game worker thread
// running the cut job: sub_82BF0CF0 (next to the "CutModel" / "CutParts" / "CUT WORK" code) dispatches to the
// functions hooked here; sub_82C83E68 and below (sub_82C7F480, sub_82C825B0, sub_82C8EA50) held most of its time.
// Each call of a stage is timed; calls over 8 ms are logged on their own, and every 10 s a summary per stage.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(mgr_cut_census, false, "MGR/Diagnostics",
                    "Diagnostic: time Blade Mode's mesh cut job (sub_82BF0CF0's stages); log calls over 8 ms and a "
                    "summary every 10 s")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Test V (2026-12-15): a cut's time is the triangulation of its cap (the flat face the cut leaves), sub_82C83E68: ear
// clipping over a linked list of the cap's outline (16-byte nodes: prev, next, index, removed). Each ear candidate is
// checked by sub_82C7F480 against EVERY other vertex still in the list, so a head cut into many pieces (outlines of
// hundreds of vertices) costs O(n^2)-O(n^3): one cut took 69.6 ms. The answer of that check only says whether any
// vertex lies in the candidate triangle, so asking only the vertices near the triangle (a grid over the outline, built
// once a triangulation) gives the same answer: the same vertices are tested the same way (the game's own inside test,
// sub_82C7DB68, is called for each), only the far ones are left out. 1 = on, 2 = both ways, the game's answer kept,
// differences counted in the [cut] summary.
REXCVAR_DEFINE_INT32(mgr_cut_fast_ears, 0, "MGR",
                     "Blade Mode cut caps: the ear test of the cap triangulation asks only the outline vertices near "
                     "the triangle (grid). 0 off, 1 on, 2 verify against the game's own test")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Test W2 (2026-12-15): with the caps' ear test fast, the other half of a cut's time is sub_82C84878 -> sub_82C83D68
// -> sub_82C825B0, which chains the cut's segments into outlines: for each free end of each segment, sub_82C7FD90
// looks through every later segment for the nearest free end (squared distance, the last of equal ones kept) and
// links the two. A grid over the ends, searched ring by ring until no unvisited cell can hold a nearer end, gives the
// same end. Same values as mgr_cut_fast_ears.
REXCVAR_DEFINE_INT32(mgr_cut_fast_links, 0, "MGR",
                     "Blade Mode cuts: the nearest free segment end (outline chaining) found through a grid. 0 off, "
                     "1 on, 2 verify against the game's own search")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

using Clock = std::chrono::steady_clock;

struct Stage {
  const char* name;
  std::atomic<uint64_t> calls{0}, ns{0}, max_ns{0}, over8{0};
};
enum { kStage853F8, kStage84878, kStage84A80, kStage84828, kStage83C18, kStage83E68, kStageCount };
Stage g_stages[kStageCount] = {{"sub_82C853F8"}, {"sub_82C84878"}, {"sub_82C84A80"},
                               {"sub_82C84828"}, {"sub_82C83C18"}, {"sub_82C83E68"}};
thread_local int t_depth = 0;  // nesting, so a long inner stage is not logged twice under its caller

bool On() {
  static const bool on = REXCVAR_GET(mgr_cut_census);
  return on;
}

template <typename F>
void Timed(int stage, PPCContext& ctx, F&& call) {
  if (!On()) {
    call();
    return;
  }
  const uint32_t r3 = ctx.r3.u32, r4 = ctx.r4.u32, r5 = ctx.r5.u32;
  ++t_depth;
  const auto t0 = Clock::now();
  call();
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  --t_depth;
  Stage& s = g_stages[stage];
  s.calls.fetch_add(1, std::memory_order_relaxed);
  s.ns.fetch_add(ns, std::memory_order_relaxed);
  uint64_t m = s.max_ns.load(std::memory_order_relaxed);
  while (ns > m && !s.max_ns.compare_exchange_weak(m, ns, std::memory_order_relaxed)) {
  }
  if (ns >= 8'000'000) {
    s.over8.fetch_add(1, std::memory_order_relaxed);
    if (t_depth == 0)
      REXLOG_INFO("[cut] {} took {:.1f} ms (r3 {:08X} r4 {:08X} r5 {:08X})", s.name, double(ns) / 1e6, r3, r4, r5);
  }
}


// ---- mgr_cut_fast_ears ----
inline const uint8_t* Host(const uint8_t* base, uint32_t a) {
  return base + a + rex::memory::detail::PhysicalHostOffset(a);
}
inline uint32_t L32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, Host(base, a), 4);
  return __builtin_bswap32(v);
}
inline float LF(const uint8_t* base, uint32_t a) {
  const uint32_t u = L32(base, a);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
inline float Ftz(float f) { return std::fpclassify(f) == FP_SUBNORMAL ? std::copysign(0.0f, f) : f; }

struct EarGrid {
  bool valid = false, unusable = false;
  uint32_t mesh = 0, nodes = 0;
  float min_x = 0, min_z = 0, cell_x = 1, cell_z = 1;
  int gx = 1, gz = 1;
  std::vector<uint32_t> start, items;  // CSR: the cell's nodes are items[start[c] .. start[c + 1])
  std::vector<uint32_t> loose;         // nodes with a non-finite position: always asked
};
thread_local EarGrid t_grid;
std::mutex g_region_mutex;
std::map<uint64_t, uint64_t> g_regions;
std::atomic<uint64_t> g_fast_calls{0}, g_fast_asked{0}, g_fast_fallback{0}, g_verify_diff{0}, g_verify_same{0};

// Position of a node (the cap outline's vertex): positions[indirection[node.index]], x at +0, z at +8.
inline uint32_t NodePosAddr(const uint8_t* base, uint32_t mesh, uint32_t node_addr) {
  const uint32_t idx = L32(base, node_addr + 8);
  return L32(base, mesh + 0) + L32(base, L32(base, mesh + 32) + idx * 4) * 16;
}

void BuildGrid(const uint8_t* base, uint32_t mesh, uint32_t cur) {
  EarGrid& g = t_grid;
  g.valid = true;
  g.unusable = true;
  g.mesh = mesh;
  g.nodes = L32(base, mesh + 28);
  std::vector<uint32_t> list;
  std::vector<float> xs, zs;
  uint32_t n = cur;
  do {
    list.push_back(n);
    n = L32(base, g.nodes + n * 16 + 4);
    if (list.size() > (1u << 16)) return;  // not a ring: leave it to the game
  } while (n != cur);
  if (list.size() < 48) return;  // small outline: the game's loop is as quick
  g.loose.clear();
  float min_x = INFINITY, max_x = -INFINITY, min_z = INFINITY, max_z = -INFINITY;
  xs.resize(list.size());
  zs.resize(list.size());
  for (size_t i = 0; i < list.size(); ++i) {
    const uint32_t pa = NodePosAddr(base, mesh, g.nodes + list[i] * 16);
    xs[i] = LF(base, pa);
    zs[i] = LF(base, pa + 8);
    if (!std::isfinite(xs[i]) || !std::isfinite(zs[i])) continue;
    min_x = std::min(min_x, xs[i]);
    max_x = std::max(max_x, xs[i]);
    min_z = std::min(min_z, zs[i]);
    max_z = std::max(max_z, zs[i]);
  }
  if (!(min_x <= max_x) || !(min_z <= max_z)) return;
  const int side = std::clamp(int(std::sqrt(double(list.size()) / 2.0)), 1, 128);
  g.gx = g.gz = side;
  g.min_x = min_x;
  g.min_z = min_z;
  g.cell_x = std::max((max_x - min_x) / side, 1e-20f);
  g.cell_z = std::max((max_z - min_z) / side, 1e-20f);
  std::vector<int> cell_of(list.size(), -1);
  g.start.assign(size_t(side) * side + 1, 0);
  for (size_t i = 0; i < list.size(); ++i) {
    if (!std::isfinite(xs[i]) || !std::isfinite(zs[i])) {
      g.loose.push_back(list[i]);
      continue;
    }
    const int cx = std::clamp(int((xs[i] - min_x) / g.cell_x), 0, side - 1);
    const int cz = std::clamp(int((zs[i] - min_z) / g.cell_z), 0, side - 1);
    cell_of[i] = cz * side + cx;
    ++g.start[cell_of[i] + 1];
  }
  for (size_t c = 1; c < g.start.size(); ++c) g.start[c] += g.start[c - 1];
  g.items.assign(g.start.back(), 0);
  std::vector<uint32_t> fill(g.start.begin(), g.start.end() - 1);
  for (size_t i = 0; i < list.size(); ++i)
    if (cell_of[i] >= 0) g.items[fill[cell_of[i]]++] = list[i];
  g.unusable = false;
}

// sub_82C7F480's answer (1 = no other outline vertex in the triangle, an ear), from the vertices near it. Returns -1
// when it cannot answer (the game's loop is run instead).
int FastEar(PPCContext& ctx, uint8_t* base, uint32_t mesh, uint32_t ear, uint32_t cur);

}  // namespace

REX_EXTERN(__imp__sub_82C7DB68);

namespace {

int FastEar(PPCContext& ctx, uint8_t* base, uint32_t mesh, uint32_t ear, uint32_t cur) {
  EarGrid& g = t_grid;
  if (!g.valid || g.mesh != mesh || g.nodes != L32(base, mesh + 28)) BuildGrid(base, mesh, cur);
  if (g.unusable) return -1;
  const uint32_t nodes = g.nodes;
  const uint32_t cur_a = nodes + cur * 16;
  const uint32_t next = L32(base, cur_a + 4), prev = L32(base, cur_a + 0);
  if (L32(base, nodes + next * 16 + 4) == prev) return 1;  // three vertices left: the game answers 1 too
  // The triangle's inside test uses two edge planes (sub_82C7F5B0) with no y: a cap in the xz plane. Anything else
  // (a degenerate edge gives (0, 1, 0)) goes to the game.
  const float p0y = LF(base, ear + 4), p1y = LF(base, ear + 20);
  if (p0y != 0.0f || p1y != 0.0f) return -1;
  uint32_t tri_pos[3], tri_idx[3];
  float tx[3], ty[3], tz[3];
  for (int k = 0; k < 3; ++k) {
    tri_idx[k] = L32(base, ear + 52 + k * 4);
    tri_pos[k] = L32(base, ear + 40 + k * 4);
    tx[k] = LF(base, tri_pos[k]);
    ty[k] = LF(base, tri_pos[k] + 4);
    tz[k] = LF(base, tri_pos[k] + 8);
    if (!std::isfinite(tx[k]) || !std::isfinite(tz[k])) return -1;
  }
  const float lo_x = std::min({tx[0], tx[1], tx[2]}), hi_x = std::max({tx[0], tx[1], tx[2]});
  const float lo_z = std::min({tz[0], tz[1], tz[2]}), hi_z = std::max({tz[0], tz[1], tz[2]});
  // Barycentric tolerance 1e-5 (the game's bounds -1e-5 and 1.00001): a vertex inside is at most a few 1e-5 of the
  // triangle's extent outside its box. 1e-3 of the extent, plus room for rounding at the coordinates' magnitude.
  const float mag = std::max({std::fabs(lo_x), std::fabs(hi_x), std::fabs(lo_z), std::fabs(hi_z)});
  const float margin = 1e-3f * std::max(hi_x - lo_x, hi_z - lo_z) + 1e-5f * mag + 1e-6f;
  const int cx0 = std::clamp(int(std::floor((lo_x - margin - g.min_x) / g.cell_x)), 0, g.gx - 1);
  const int cx1 = std::clamp(int(std::floor((hi_x + margin - g.min_x) / g.cell_x)), 0, g.gx - 1);
  const int cz0 = std::clamp(int(std::floor((lo_z - margin - g.min_z) / g.cell_z)), 0, g.gz - 1);
  const int cz1 = std::clamp(int(std::floor((hi_z + margin - g.min_z) / g.cell_z)), 0, g.gz - 1);
  uint64_t asked = 0;
  auto test = [&](uint32_t v) -> bool {  // true: v is inside (not an ear)
    const uint32_t va = nodes + v * 16;
    if (L32(base, nodes + L32(base, va + 0) * 16 + 4) != v) return false;  // no longer in the outline
    const uint32_t idx = L32(base, va + 8);
    if (idx == tri_idx[0] || idx == tri_idx[1] || idx == tri_idx[2]) return false;
    const uint32_t pa = L32(base, mesh + 0) + L32(base, L32(base, mesh + 32) + idx * 4) * 16;
    const float px = LF(base, pa), py = LF(base, pa + 4), pz = LF(base, pa + 8);
    if (std::isfinite(px) && std::isfinite(pz) &&
        (px < lo_x - margin || px > hi_x + margin || pz < lo_z - margin || pz > hi_z + margin))
      return false;
    // The game's "same point as a corner" skip: vsubfp (flush mode), then z*z, x*x+, y*y+ rounded to single.
    for (int k = 0; k < 3; ++k) {
      const float dx = Ftz(Ftz(px) - Ftz(tx[k])), dy = Ftz(Ftz(py) - Ftz(ty[k])), dz = Ftz(Ftz(pz) - Ftz(tz[k]));
      const double zz = double(float(double(dz) * double(dz)));
      const double xx = double(float(std::fma(double(dx), double(dx), zz)));
      const double d2 = double(float(std::fma(double(dy), double(dy), xx)));
      if (!(d2 > double(9.999999439624929e-11f))) return false;
    }
    ++asked;
    ctx.r3.u64 = ear;
    ctx.r4.u64 = pa;
    __imp__sub_82C7DB68(ctx, base);
    return ctx.r3.u32 != 0;
  };
  int answer = 1;
  for (int cz = cz0; cz <= cz1 && answer; ++cz)
    for (int cx = cx0; cx <= cx1 && answer; ++cx) {
      const int c = cz * g.gx + cx;
      for (uint32_t i = g.start[c]; i < g.start[c + 1]; ++i)
        if (test(g.items[i])) {
          answer = 0;
          break;
        }
    }
  for (size_t i = 0; i < g.loose.size() && answer; ++i)
    if (test(g.loose[i])) answer = 0;
  g_fast_asked.fetch_add(asked, std::memory_order_relaxed);
  return answer;
}

// ---- mgr_cut_fast_links ----
// sub_82C7FD90's state (r3): +0 positions (vec4), +8 segments (28 bytes: linked segment for end 0 and 1, linked end
// for end 0 and 1 (-1 = free), point index of end 0 and 1, flag), +12 segment count.
struct LinkGrid {
  bool valid = false, unusable = false;
  uint32_t state = 0, segs = 0, count = 0;
  float min_x = 0, min_z = 0, cell = 1;
  int gx = 1, gz = 1;
  std::vector<uint32_t> start, items;  // CSR over ends (segment << 1 | end)
  std::vector<float> ex, ey, ez;       // end positions, by (segment << 1 | end)
};
thread_local LinkGrid t_links;
std::atomic<uint64_t> g_link_calls{0}, g_link_asked{0}, g_link_fallback{0}, g_link_same{0}, g_link_diff{0};

void BuildLinkGrid(const uint8_t* base, uint32_t state) {
  LinkGrid& g = t_links;
  g.valid = true;
  g.unusable = true;
  g.state = state;
  g.segs = L32(base, state + 8);
  g.count = L32(base, state + 12);
  const uint32_t n = g.count;
  if (n < 48 || n > (1u << 20)) return;
  const uint32_t pos = L32(base, state + 0);
  g.ex.resize(2 * n);
  g.ey.resize(2 * n);
  g.ez.resize(2 * n);
  float min_x = INFINITY, max_x = -INFINITY, min_z = INFINITY, max_z = -INFINITY;
  for (uint32_t e = 0; e < 2 * n; ++e) {
    const uint32_t pa = pos + L32(base, g.segs + (e >> 1) * 28 + 16 + (e & 1) * 4) * 16;
    g.ex[e] = LF(base, pa);
    g.ey[e] = LF(base, pa + 4);
    g.ez[e] = LF(base, pa + 8);
    // A non-finite coordinate changes the game's comparisons (NaN is taken): the game answers.
    if (!std::isfinite(g.ex[e]) || !std::isfinite(g.ey[e]) || !std::isfinite(g.ez[e])) return;
    min_x = std::min(min_x, g.ex[e]);
    max_x = std::max(max_x, g.ex[e]);
    min_z = std::min(min_z, g.ez[e]);
    max_z = std::max(max_z, g.ez[e]);
  }
  const float extent = std::max(max_x - min_x, max_z - min_z);
  const int side = std::clamp(int(std::sqrt(double(n))), 1, 256);
  g.cell = std::max(extent / side, 1e-20f);
  g.gx = std::clamp(int((max_x - min_x) / g.cell) + 1, 1, 512);
  g.gz = std::clamp(int((max_z - min_z) / g.cell) + 1, 1, 512);
  g.min_x = min_x;
  g.min_z = min_z;
  std::vector<int> cell_of(2 * n);
  g.start.assign(size_t(g.gx) * g.gz + 1, 0);
  for (uint32_t e = 0; e < 2 * n; ++e) {
    const int cx = std::clamp(int((g.ex[e] - min_x) / g.cell), 0, g.gx - 1);
    const int cz = std::clamp(int((g.ez[e] - min_z) / g.cell), 0, g.gz - 1);
    cell_of[e] = cz * g.gx + cx;
    ++g.start[cell_of[e] + 1];
  }
  for (size_t c = 1; c < g.start.size(); ++c) g.start[c] += g.start[c - 1];
  g.items.assign(g.start.back(), 0);
  std::vector<uint32_t> fill(g.start.begin(), g.start.end() - 1);
  for (uint32_t e = 0; e < 2 * n; ++e) g.items[fill[cell_of[e]]++] = e;
  g.unusable = false;
}

// The game's squared distance: vsubfp (flush mode) of the two vec4, then z*z, x*x+, y*y+ rounded to single.
inline double GameDist2(float ax, float ay, float az, float bx, float by, float bz) {
  const float dx = Ftz(Ftz(ax) - Ftz(bx)), dy = Ftz(Ftz(ay) - Ftz(by)), dz = Ftz(Ftz(az) - Ftz(bz));
  const double zz = double(float(double(dz) * double(dz)));
  const double xx = double(float(std::fma(double(dx), double(dx), zz)));
  return double(float(std::fma(double(dy), double(dy), xx)));
}

// The end sub_82C7FD90 would link segment i's end s to: (segment << 1 | end), or -1 for none; -2 if it cannot tell.
int64_t FastLink(const uint8_t* base, uint32_t state, uint32_t i, uint32_t s) {
  LinkGrid& g = t_links;
  if (!g.valid || g.state != state || g.segs != L32(base, state + 8) || g.count != L32(base, state + 12))
    BuildLinkGrid(base, state);
  if (g.unusable || i >= g.count) return -2;
  const uint32_t me = i << 1 | s;
  const float px = g.ex[me], py = g.ey[me], pz = g.ez[me];
  const int pcx = std::clamp(int((px - g.min_x) / g.cell), 0, g.gx - 1);
  const int pcz = std::clamp(int((pz - g.min_z) / g.cell), 0, g.gz - 1);
  double best = double(3.4028234663852886e+38f);
  int64_t best_end = -1;
  uint64_t asked = 0;
  const int max_ring = std::max(g.gx, g.gz);
  for (int ring = 0; ring <= max_ring; ++ring) {
    for (int cz = pcz - ring; cz <= pcz + ring; ++cz) {
      if (cz < 0 || cz >= g.gz) continue;
      const bool edge_row = cz == pcz - ring || cz == pcz + ring;
      for (int cx = pcx - ring; cx <= pcx + ring; cx += edge_row ? 1 : 2 * ring) {
        if (cx >= 0 && cx < g.gx) {
          const int c = cz * g.gx + cx;
          for (uint32_t k = g.start[c]; k < g.start[c + 1]; ++k) {
            const uint32_t e = g.items[k], j = e >> 1, end = e & 1;
            if (j <= i) continue;  // the game looks at later segments only
            const uint32_t rec = g.segs + j * 28;
            if (L32(base, rec + 0) == i || L32(base, rec + 4) == i) continue;
            if (L32(base, rec + 8 + end * 4) != 0xFFFFFFFFu) continue;
            ++asked;
            const double d2 = GameDist2(px, py, pz, g.ex[e], g.ey[e], g.ez[e]);
            // The game keeps a later one at an equal distance: the largest (segment, end) of the smallest.
            if (d2 < best || (d2 == best && int64_t(e) > best_end)) {
              best = d2;
              best_end = e;
            }
          }
        }
        if (ring == 0) break;
      }
    }
    // Every end not visited yet is at least 'ring' cells away in x or z.
    const double reach = double(ring) * double(g.cell);
    if (best_end >= 0 && best < reach * reach * (1.0 - 1e-4)) break;
  }
  g_link_asked.fetch_add(asked, std::memory_order_relaxed);
  return best_end;
}

}  // namespace

#define MGR_CUT_HOOK(fn, stage)                                     \
  REX_EXTERN(__imp__##fn);                                          \
  REX_HOOK_RAW(fn) { Timed(stage, ctx, [&] { __imp__##fn(ctx, base); }); }

MGR_CUT_HOOK(sub_82C853F8, kStage853F8)
MGR_CUT_HOOK(sub_82C84878, kStage84878)
MGR_CUT_HOOK(sub_82C84A80, kStage84A80)
MGR_CUT_HOOK(sub_82C84828, kStage84828)
MGR_CUT_HOOK(sub_82C83C18, kStage83C18)
REX_EXTERN(__imp__sub_82C83E68);
REX_HOOK_RAW(sub_82C83E68) {
  if (On()) {  // test AB: where the cut's positions (+0) and cap indices (+36) are, by MB
    const uint32_t mesh = ctx.r3.u32;
    std::lock_guard lock(g_region_mutex);
    ++g_regions[(uint64_t(L32(base, mesh + 0) >> 20) << 32) | (L32(base, mesh + 36) >> 20)];
  }
  t_grid.valid = false;  // a new triangulation: the grid is built at its first ear test
  Timed(kStage83E68, ctx, [&] { __imp__sub_82C83E68(ctx, base); });
  t_grid.valid = false;
}

REX_EXTERN(__imp__sub_82C7F480);
REX_HOOK_RAW(sub_82C7F480) {
  static const int mode = REXCVAR_GET(mgr_cut_fast_ears);
  if (mode == 0) {
    __imp__sub_82C7F480(ctx, base);
    return;
  }
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
  g_fast_calls.fetch_add(1, std::memory_order_relaxed);
  const int fast = FastEar(ctx, base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  if (fast < 0 || mode == 2) {
    if (fast < 0) g_fast_fallback.fetch_add(1, std::memory_order_relaxed);
    ctx.r3.u64 = r3;
    ctx.r4.u64 = r4;
    ctx.r5.u64 = r5;
    __imp__sub_82C7F480(ctx, base);
    if (fast >= 0) (int(ctx.r3.u32 != 0) == fast ? g_verify_same : g_verify_diff).fetch_add(1);
    return;
  }
  ctx.r3.u64 = uint64_t(fast);
}


REX_EXTERN(__imp__sub_82C825B0);
REX_HOOK_RAW(sub_82C825B0) {
  t_links.valid = false;  // new segments: the grid is built at the first search
  __imp__sub_82C825B0(ctx, base);
  t_links.valid = false;
}

REX_EXTERN(__imp__sub_82C7FD90);
REX_HOOK_RAW(sub_82C7FD90) {
  static const int mode = REXCVAR_GET(mgr_cut_fast_links);
  if (mode == 0) {
    __imp__sub_82C7FD90(ctx, base);
    return;
  }
  const uint32_t state = ctx.r3.u32, i = ctx.r4.u32, s = ctx.r5.u32;
  g_link_calls.fetch_add(1, std::memory_order_relaxed);
  const int64_t fast = s <= 1 ? FastLink(base, state, i, s) : -2;
  if (fast == -2 || mode == 2) {
    if (fast == -2) g_link_fallback.fetch_add(1, std::memory_order_relaxed);
    __imp__sub_82C7FD90(ctx, base);
    if (fast != -2) {
      const uint32_t segs = L32(base, state + 8), rec = segs + i * 28;
      const int64_t game = ctx.r3.u32 ? int64_t(L32(base, rec + s * 4) << 1 | (L32(base, rec + 8 + s * 4) & 1)) : -1;
      (game == fast ? g_link_same : g_link_diff).fetch_add(1);
    }
    return;
  }
  if (fast < 0) {
    ctx.r3.u64 = 0;
    return;
  }
  // The game's links, both ways.
  const uint32_t segs = L32(base, state + 8), j = uint32_t(fast >> 1), end = uint32_t(fast & 1);
  auto store = [&](uint32_t a, uint32_t v) {
    const uint32_t b = __builtin_bswap32(v);
    std::memcpy(const_cast<uint8_t*>(Host(base, a)), &b, 4);
  };
  store(segs + i * 28 + s * 4, j);
  store(segs + i * 28 + 8 + s * 4, end);
  store(segs + j * 28 + end * 4, i);
  store(segs + j * 28 + 8 + end * 4, s);
  ctx.r3.u64 = 1;
}

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame: the worst second of the last 10 s (the game's frames,
// Swap to Swap), as the on-screen counter shows it, and the frames over 20 / 25 ms. Always on (two clock reads).
void MgrFrameStatsTick() {
  static Clock::time_point last_frame{}, window_start{}, block_start{};
  static uint32_t window_frames = 0, worst_window = ~0u, over20 = 0, over25 = 0, frames = 0;
  static double worst_ms = 0;
  const auto now = Clock::now();
  if (last_frame != Clock::time_point{}) {
    const double ms = std::chrono::duration<double, std::milli>(now - last_frame).count();
    over20 += ms > 20.0;
    over25 += ms > 25.0;
    worst_ms = std::max(worst_ms, ms);
  } else {
    window_start = block_start = now;
  }
  last_frame = now;
  ++frames;
  ++window_frames;
  if (now - window_start >= std::chrono::seconds(1)) {
    worst_window = std::min(worst_window, window_frames);
    window_frames = 0;
    window_start = now;
  }
  if (now - block_start >= std::chrono::seconds(10)) {
    REXLOG_INFO("[frames] 10 s, {} frames: worst second {} fps, frames over 20 ms {}, over 25 ms {}, longest {:.1f} ms",
                frames, worst_window == ~0u ? 0u : worst_window, over20, over25, worst_ms);
    block_start = now;
    worst_window = ~0u;
    over20 = over25 = frames = 0;
    worst_ms = 0;
  }
}

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame.
void MgrCutCensusTick() {
  if (!On()) return;
  static Clock::time_point last{};
  static uint64_t frames = 0;
  const auto now = Clock::now();
  ++frames;
  if (last == Clock::time_point{}) last = now;
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  std::string line;
  for (Stage& s : g_stages) {
    const uint64_t calls = s.calls.exchange(0), ns = s.ns.exchange(0), mx = s.max_ns.exchange(0),
                   over = s.over8.exchange(0);
    if (!calls) continue;
    line += fmt::format(" {} {} calls {:.1f} ms (max {:.1f} ms, {} over 8 ms);", s.name, calls, double(ns) / 1e6,
                        double(mx) / 1e6, over);
  }
  REXLOG_INFO("[cut] 10 s, {} frames:{}", frames, line.empty() ? std::string(" no cut job") : line);
  if (const uint64_t calls = g_fast_calls.exchange(0)) {
    const uint64_t asked = g_fast_asked.exchange(0), fb = g_fast_fallback.exchange(0), same = g_verify_same.exchange(0),
                   diff = g_verify_diff.exchange(0);
    REXLOG_INFO("[cut] fast ears: {} ear tests, {:.1f} vertices asked each, {} left to the game; verified {} same, "
                "{} DIFFERENT", calls, calls > fb ? double(asked) / double(calls - fb) : 0.0, fb, same, diff);
  }
  {
    std::lock_guard lock(g_region_mutex);
    if (!g_regions.empty()) {
      std::string r;
      for (const auto& [k, n] : g_regions)
        r += fmt::format(" positions {:03X}xxxxx cap indices {:03X}xxxxx x{};", uint32_t(k >> 32),
                         uint32_t(k & 0xFFFFFFFF), n);
      REXLOG_INFO("[cut] cap triangulations by MB:{}", r);
      g_regions.clear();
    }
  }
  if (const uint64_t calls = g_link_calls.exchange(0)) {
    const uint64_t asked = g_link_asked.exchange(0), fb = g_link_fallback.exchange(0), same = g_link_same.exchange(0),
                   diff = g_link_diff.exchange(0);
    REXLOG_INFO("[cut] fast links: {} searches, {:.1f} ends asked each, {} left to the game; verified {} same, "
                "{} DIFFERENT", calls, calls > fb ? double(asked) / double(calls - fb) : 0.0, fb, same, diff);
  }
  frames = 0;
}
