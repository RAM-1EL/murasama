// Diagnostic (--mgr_collision_census=true): how much Havok collision work Blade Mode's pieces cost.
//
// Test O (2026-12-15) found the thread that saturates in Blade Mode in Havok's narrow phase for convex-list shapes:
// sub_824444B0 (timer markers "LtCvxList", "StcheckHull", "Stchildren"; reached only through Havok's agent tables,
// r3/r4 = the two bodies, r5 = the input, r6 = the collector) tests the pair's hulls (sub_8245F120) and, when they
// touch, each child against the other body (sub_8245F618, marker "TtGsk", 91 % of that thread's time in heavy Blade
// Mode). Every 10 s this logs, per frame: the pair tests, the distinct pairs, how many went down to the children, and
// the time spent in both.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(mgr_collision_census, false, "MGR/Diagnostics",
                    "Diagnostic: every 10 s, log Havok's convex-list pair tests a frame (Blade Mode pieces)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Test Q (2026-12-15): sub_8245F618 tests each child of a convex-list body (r3) against the other body (r4); the shape
// type is the byte at +8 of each body's shape (the function's own check, lbz r11,8(r31)). A pair whose two shapes have
// the same type is taken for two Blade Mode pieces (convex lists both); the ground and the level are other types. With
// this on, such a pair's child test is skipped: its collector stays as the caller set it (no contact), so the pieces
// stop pushing each other and still land on the ground.
REXCVAR_DEFINE_BOOL(mgr_havok_skip_piece_pairs, false, "MGR",
                    "Blade Mode: skip Havok's child collision tests between two convex-list bodies (piece against "
                    "piece); the pieces still collide with the ground and the level")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Switch 2 (2026-12-15, before limiting the pieces): every second, how many Blade Mode pieces Havok works on (the
// convex-list bodies sub_8245F618 tests the children of, r3: a piece touching something), how many are drawn in the
// scene (draws whose index buffer is in the dynamic pool, counted by QueueDraw in backend/queued.cpp), the time Havok
// spends in those child tests, and how long each piece stayed in Havok's work (from its first test to its last: a
// piece missing for 1 s has gone to sleep or away). The cvar (mgr_debris_census) is defined in backend/queued.cpp.
namespace renut::gpu {
bool MgrDebrisCensusOn();
uint64_t TakeDebrisSceneDraws(uint64_t* distinct);
void NoteDebrisFrame();
}  // namespace renut::gpu

namespace {

inline uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address + rex::memory::detail::PhysicalHostOffset(address), 4);
  return __builtin_bswap32(v);
}
inline uint8_t Load8(const uint8_t* base, uint32_t address) {
  return base[address + rex::memory::detail::PhysicalHostOffset(address)];
}

using Clock = std::chrono::steady_clock;

struct Interval {
  uint64_t pair_calls = 0, child_calls = 0;
  uint64_t pair_ns = 0, child_ns = 0;
  uint64_t frames = 0;
  uint64_t skipped = 0;
  std::unordered_set<uint64_t> pairs;
  std::map<uint32_t, uint64_t> types;  // (type A << 8 | type B) -> child tests
};

std::mutex g_mutex;
Interval g_now;
Clock::time_point g_last{};

// mgr_debris_census, under g_debris_mutex.
struct PieceLife {
  Clock::time_point first, last;
};
std::mutex g_debris_mutex;
std::unordered_map<uint32_t, PieceLife> g_pieces;  // body -> its time in Havok's work
std::unordered_set<uint32_t> g_second_bodies;      // the bodies tested this second
uint64_t g_second_ns = 0, g_second_tests = 0, g_second_frames = 0, g_second_max_active = 0;
std::unordered_set<uint32_t> g_frame_bodies;  // this frame's (the second's busiest frame)
uint64_t g_life_bins[6] = {};                 // ended lives: <0.5 s, <1, <2, <4, <8, longer (the 10 s report)
uint64_t g_life_total_ms = 0, g_life_count = 0;
Clock::time_point g_second_start{}, g_ten_start{};

}  // namespace

REX_EXTERN(__imp__sub_824444B0);
REX_HOOK_RAW(sub_824444B0) {
  static const bool on = REXCVAR_GET(mgr_collision_census);
  if (!on) {
    __imp__sub_824444B0(ctx, base);
    return;
  }
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  const auto t0 = Clock::now();
  __imp__sub_824444B0(ctx, base);
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  const uint64_t key = a < b ? (uint64_t(a) << 32 | b) : (uint64_t(b) << 32 | a);
  std::lock_guard lock(g_mutex);
  ++g_now.pair_calls;
  g_now.pair_ns += ns;
  g_now.pairs.insert(key);
}

REX_EXTERN(__imp__sub_8245F618);
static void ChildTest(PPCContext& ctx, uint8_t* base);

REX_HOOK_RAW(sub_8245F618) {
  static const bool debris = renut::gpu::MgrDebrisCensusOn();
  if (!debris) {
    ChildTest(ctx, base);
    return;
  }
  const uint32_t piece = ctx.r3.u32;
  const auto t0 = Clock::now();
  ChildTest(ctx, base);
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  std::lock_guard lock(g_debris_mutex);
  ++g_second_tests;
  g_second_ns += ns;
  g_second_bodies.insert(piece);
  g_frame_bodies.insert(piece);
  auto [it, fresh] = g_pieces.try_emplace(piece, PieceLife{t0, t0});
  it->second.last = t0;
}

static void ChildTest(PPCContext& ctx, uint8_t* base) {
  static const bool on = REXCVAR_GET(mgr_collision_census);
  static const bool skip = REXCVAR_GET(mgr_havok_skip_piece_pairs);
  if (!on && !skip) {
    __imp__sub_8245F618(ctx, base);
    return;
  }
  const uint32_t body_a = ctx.r3.u32, body_b = ctx.r4.u32;
  const uint32_t shape_a = body_a ? Load32(base, body_a) : 0, shape_b = body_b ? Load32(base, body_b) : 0;
  const uint32_t type_a = shape_a ? Load8(base, shape_a + 8) : 0xFF, type_b = shape_b ? Load8(base, shape_b + 8) : 0xFF;
  if (skip && shape_a && type_a == type_b) {
    if (on) {
      std::lock_guard lock(g_mutex);
      ++g_now.skipped;
      ++g_now.types[type_a << 8 | type_b];
    }
    return;
  }
  if (!on) {
    __imp__sub_8245F618(ctx, base);
    return;
  }
  const auto t0 = Clock::now();
  __imp__sub_8245F618(ctx, base);
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  std::lock_guard lock(g_mutex);
  ++g_now.child_calls;
  g_now.child_ns += ns;
  ++g_now.types[type_a << 8 | type_b];
}

namespace {
void DebrisCensusTick() {
  renut::gpu::NoteDebrisFrame();
  const auto now = Clock::now();
  std::lock_guard lock(g_debris_mutex);
  ++g_second_frames;
  g_second_max_active = std::max<uint64_t>(g_second_max_active, g_frame_bodies.size());
  g_frame_bodies.clear();
  if (g_second_start == Clock::time_point{}) g_second_start = g_ten_start = now;
  if (now - g_second_start < std::chrono::seconds(1)) return;
  const double secs = std::chrono::duration<double>(now - g_second_start).count();
  g_second_start = now;
  // Lives that ended: not tested for 1 s.
  for (auto it = g_pieces.begin(); it != g_pieces.end();) {
    if (now - it->second.last < std::chrono::seconds(1)) {
      ++it;
      continue;
    }
    const double life = std::chrono::duration<double>(it->second.last - it->second.first).count();
    const int bin = life < 0.5 ? 0 : life < 1 ? 1 : life < 2 ? 2 : life < 4 ? 3 : life < 8 ? 4 : 5;
    ++g_life_bins[bin];
    g_life_total_ms += uint64_t(life * 1000.0);
    ++g_life_count;
    it = g_pieces.erase(it);
  }
  uint64_t distinct = 0;
  const uint64_t draws = renut::gpu::TakeDebrisSceneDraws(&distinct);
  const double f = g_second_frames ? double(g_second_frames) : 1.0;
  if (!g_second_bodies.empty() || draws)
    REXLOG_INFO("[debris] 1 s, {} frames ({:.0f} fps): pieces in Havok's work {} this second, at most {} in a frame, "
                "{} tracked; their child tests {:.0f} a frame, {:.2f} ms a frame; piece draws in the scene {:.0f} a "
                "frame ({:.0f} distinct index buffers a frame)",
                g_second_frames, double(g_second_frames) / secs, g_second_bodies.size(), g_second_max_active,
                g_pieces.size(), double(g_second_tests) / f, double(g_second_ns) / f / 1e6, double(draws) / f,
                double(distinct) / f);
  g_second_bodies.clear();
  g_second_ns = g_second_tests = g_second_frames = g_second_max_active = 0;
  if (now - g_ten_start >= std::chrono::seconds(10)) {
    g_ten_start = now;
    if (g_life_count)
      REXLOG_INFO("[debris] 10 s: {} pieces left Havok's work, average {:.2f} s in it; under 0.5 s {}, 0.5-1 s {}, "
                  "1-2 s {}, 2-4 s {}, 4-8 s {}, longer {}",
                  g_life_count, double(g_life_total_ms) / double(g_life_count) / 1000.0, g_life_bins[0],
                  g_life_bins[1], g_life_bins[2], g_life_bins[3], g_life_bins[4], g_life_bins[5]);
    for (auto& b : g_life_bins) b = 0;
    g_life_total_ms = g_life_count = 0;
  }
}
}  // namespace

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame.
void MgrCollisionCensusTick() {
  static const bool debris = renut::gpu::MgrDebrisCensusOn();
  if (debris) DebrisCensusTick();
  static const bool on = REXCVAR_GET(mgr_collision_census);
  if (!on) return;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  ++g_now.frames;
  if (g_last == Clock::time_point{}) g_last = now;
  if (now - g_last < std::chrono::seconds(10)) return;
  g_last = now;
  const double f = g_now.frames ? double(g_now.frames) : 1.0;
  REXLOG_INFO("[collision] 10 s, {} frames: convex-list pair tests {:.0f} a frame ({} distinct pairs in the interval), "
              "{:.2f} ms a frame in them; down to the children {:.0f} a frame, {:.2f} ms a frame",
              g_now.frames, double(g_now.pair_calls) / f, g_now.pairs.size(), double(g_now.pair_ns) / f / 1e6,
              double(g_now.child_calls) / f, double(g_now.child_ns) / f / 1e6);
  if (!g_now.types.empty()) {
    std::vector<std::pair<uint64_t, uint32_t>> v;
    for (const auto& [k, n] : g_now.types) v.push_back({n, k});
    std::sort(v.rbegin(), v.rend());
    std::string line;
    for (size_t i = 0; i < v.size() && i < 8; ++i)
      line += fmt::format(" {:02X}/{:02X} {:.0f};", v[i].second >> 8, v[i].second & 0xFF, double(v[i].first) / f);
    REXLOG_INFO("[collision] child tests a frame by shape types (convex list / other):{} skipped (piece against "
                "piece) {:.0f} a frame", line, double(g_now.skipped) / f);
  }
  g_now = Interval{};
}
