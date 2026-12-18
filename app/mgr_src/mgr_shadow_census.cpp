// Diagnostic (--mgr_shadow_census=true): what the game's own code spends on the cut pieces' shadow map draws.
//
// Test AD (2026-12-15): renut_shadow_skip_debris drops the pieces' shadow map draws on the game's thread before our
// capture, but the game still prepares each one. Its render list loop (sub_82C38B38) draws an entry through
// sub_82C38418 (r3 = the entry: +0 its model, whose +168 is the primitive list and +172 the mesh), which sets up the
// material (sub_82C37E88, the submit thread's hottest function) and then each subset (sub_82C31578 -> sub_82C2DEC8
// geometry, sub_827B0A80 the draw). This counts, every 10 s, the entries drawn into the shadow map (the device's
// render target 0 and depth stencil those the render thread last saw the 1024x1024 shadow map with) by the top
// nibble of their primitive list, mesh and the index buffer header the device has after them (0xE = the dynamic pool
// of the cut pieces), with the time spent in them, and the other passes' entries.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(mgr_shadow_census, false, "MGR/Diagnostics",
                    "Diagnostic: every 10 s, the game's shadow map entries (sub_82C38418) by where their buffers are, "
                    "and the time spent in them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Switch 2 (2026-12-15, level 3 of the pieces' shadows, test AE: 135-362 such entries a frame, 0.4-1.1 ms of the
// game's own code a frame in heavy Blade Mode). Nothing in an entry tells a cut piece before it draws (its model and
// lists are on the same heap as the others'), so the hook learns: an entry drawn into the shadow map whose draws used an
// index buffer in the dynamic pool (0xExxxxxxx, test AB: only the cut pieces) is remembered by its model, primitive
// list and mesh, and the next time that one comes to the shadow map it is left out whole (material and subsets: it is
// as if it were not in the list). What is learned is forgotten every 10 s. 1 = on, 2 = on and counted in the census.
REXCVAR_DEFINE_INT32(mgr_shadow_skip_debris_entries, 0, "MGR",
                     "The cut pieces' entries in the shadow map's render list are left out before the game prepares "
                     "them (learned from their first draw: see renut_shadow_skip_debris). 0 = off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Switch 2 (2026-12-15, fix 2 of the pieces' depth-only pass, test AK: their colour draws test and write depth
// themselves, GEQUAL, so the depth-only draws before them are redundant; renut_skip_debris_prepass drops them only
// after the game has prepared them). The render list loop sub_82C38B38 is reached from five pass functions
// (sub_82C38E10, sub_82C38C68, sub_82C38CE8, sub_82C38BD8, sub_82C62E98), which the hooks below number 1-5. An entry
// that draws a piece without a pixel shader (index buffer in 0xExxxxxxx, no pixel shader set after it) is remembered by
// its pass, model, primitive list and mesh; once seen so in 3 frames, and never with a pixel shader under the same key,
// it is left out whole. A key seen drawing a piece with a pixel shader is never left out. Forgotten every 10 s.
REXCVAR_DEFINE_INT32(mgr_skip_debris_prepass_entries, 0, "MGR",
                     "The cut pieces' depth-only render list entries are left out before the game prepares them "
                     "(learned; see renut_skip_debris_prepass). 0 = off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {
extern std::atomic<uint32_t> g_shadow_rt0_va, g_shadow_ds_va;
}

namespace {

inline uint32_t L32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a + rex::memory::detail::PhysicalHostOffset(a), 4);
  return __builtin_bswap32(v);
}

constexpr uint32_t kDeviceGlobal = 0x83ACD818;  // the game's D3D device pointer (sub_827AAFA8)
constexpr uint32_t kDeviceIndexBuffer = 12812, kDeviceRenderTarget0 = 12816, kDeviceDepthStencil = 12832;
constexpr uint32_t kDevicePixelShader = 13068;

struct Bucket {
  uint64_t calls = 0, ns = 0;
};
std::mutex g_mutex;
std::map<uint32_t, Bucket> g_shadow;  // (list nibble << 8 | mesh nibble << 4 | index buffer nibble)
Bucket g_other;
uint64_t g_frames = 0;
uint64_t g_skipped = 0, g_learned = 0;  // the 10 s report's (mgr_shadow_skip_debris_entries)

struct Key {
  uint32_t model, list, mesh;
  bool operator==(const Key& o) const { return model == o.model && list == o.list && mesh == o.mesh; }
};
struct KeyHash {
  size_t operator()(const Key& k) const {
    return size_t((uint64_t(k.model) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(k.list) << 29) ^ k.mesh);
  }
};
// mgr_skip_debris_prepass_entries, under g_debris_mutex.
struct PassKey {
  uint32_t pass, model, list, mesh;
  bool operator==(const PassKey& o) const {
    return pass == o.pass && model == o.model && list == o.list && mesh == o.mesh;
  }
};
struct PassKeyHash {
  size_t operator()(const PassKey& k) const {
    return size_t((uint64_t(k.model) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(k.list) << 29) ^ k.mesh ^
                  (uint64_t(k.pass) << 61));
  }
};
struct PrepassSeen {
  uint32_t frames = 0;    // frames it was seen depth-only in
  uint64_t last_frame = ~0ull;
  bool colour = false;    // seen drawing a piece with a pixel shader: never left out
};
std::unordered_map<PassKey, PrepassSeen, PassKeyHash> g_prepass;
uint64_t g_prepass_frame = 0;  // MgrShadowCensusTick's frame number
uint64_t g_prepass_skipped = 0, g_prepass_learned = 0, g_prepass_conflicts = 0;
uint64_t g_pass_depth[6] = {}, g_pass_colour[6] = {};  // the pieces' entries by pass, the 10 s report's
thread_local uint32_t t_pass = 0;                     // the pass function the render list loop runs under

std::mutex g_debris_mutex;
std::unordered_set<Key, KeyHash> g_debris;  // under g_debris_mutex
std::atomic<uint32_t> g_debris_epoch{0};    // bumped every 10 s: the set is cleared at the next entry
uint32_t g_debris_seen_epoch = 0;           // under g_debris_mutex

}  // namespace

REX_EXTERN(__imp__sub_82C38418);
REX_HOOK_RAW(sub_82C38418) {
  static const bool on = REXCVAR_GET(mgr_shadow_census);
  static const int skip = REXCVAR_GET(mgr_shadow_skip_debris_entries);
  static const int prepass_on = REXCVAR_GET(mgr_skip_debris_prepass_entries);
  if (!on && !skip && !prepass_on) {
    __imp__sub_82C38418(ctx, base);
    return;
  }
  const uint32_t entry = ctx.r3.u32;
  const uint32_t device = L32(base, kDeviceGlobal);
  const uint32_t ds = renut::gpu::g_shadow_ds_va.load(std::memory_order_relaxed);
  const bool shadow = device && ds && L32(base, device + kDeviceDepthStencil) == ds &&
                      L32(base, device + kDeviceRenderTarget0) ==
                          renut::gpu::g_shadow_rt0_va.load(std::memory_order_relaxed);
  const uint32_t model = entry ? L32(base, entry + 0) : 0;
  const uint32_t list = model ? L32(base, model + 168) : 0, mesh = model ? L32(base, model + 172) : 0;
  static const int prepass = REXCVAR_GET(mgr_skip_debris_prepass_entries);
  const Key key{model, list, mesh};
  const PassKey pkey{t_pass, model, list, mesh};
  if (prepass && !shadow && model && t_pass) {
    std::lock_guard lock(g_debris_mutex);
    auto it = g_prepass.find(pkey);
    if (it != g_prepass.end() && !it->second.colour && it->second.frames >= 3) {
      ++g_prepass_skipped;
      ctx.r3.u64 = 1;  // drawn, as far as the caller knows
      return;
    }
  }
  if (skip && shadow && model) {
    std::lock_guard lock(g_debris_mutex);
    const uint32_t epoch = g_debris_epoch.load(std::memory_order_relaxed);
    if (epoch != g_debris_seen_epoch || g_debris.size() > 8192) {
      g_debris.clear();
      g_debris_seen_epoch = epoch;
    }
    if (g_debris.count(key)) {
      ++g_skipped;
      ctx.r3.u64 = 1;  // drawn, as far as the caller knows
      return;
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  __imp__sub_82C38418(ctx, base);
  const uint64_t ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  const uint32_t ib = device ? L32(base, device + kDeviceIndexBuffer) : 0;
  if (prepass && !shadow && model && t_pass && (ib >> 28) == 0xE) {
    const uint32_t ps = L32(base, device + kDevicePixelShader);
    std::lock_guard lock(g_debris_mutex);
    if (g_prepass.size() > 16384) g_prepass.clear();
    PrepassSeen& seen = g_prepass[pkey];
    if (ps) {
      if (!seen.colour && seen.frames) ++g_prepass_conflicts;
      seen.colour = true;
      ++g_pass_colour[std::min<uint32_t>(t_pass, 5)];
    } else {
      ++g_pass_depth[std::min<uint32_t>(t_pass, 5)];
      if (seen.last_frame != g_prepass_frame) {
        seen.last_frame = g_prepass_frame;
        if (++seen.frames == 3 && !seen.colour) ++g_prepass_learned;
      }
    }
  }
  if (skip && shadow && model && (ib >> 28) == 0xE) {
    std::lock_guard lock(g_debris_mutex);
    if (g_debris.insert(key).second)
      ++g_learned;
  }
  if (!on)
    return;
  std::lock_guard lock(g_mutex);
  Bucket& b = shadow ? g_shadow[(list >> 28) << 8 | (mesh >> 28) << 4 | (ib >> 28)] : g_other;
  ++b.calls;
  b.ns += ns;
}

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame.
void MgrShadowCensusTick() {
  static const bool on = REXCVAR_GET(mgr_shadow_census);
  static const int skip = REXCVAR_GET(mgr_shadow_skip_debris_entries);
  static const int prepass = REXCVAR_GET(mgr_skip_debris_prepass_entries);
  if (!on && !skip && !prepass) return;
  if (prepass) {
    std::lock_guard debris(g_debris_mutex);
    ++g_prepass_frame;
  }
  static auto last = std::chrono::steady_clock::now();
  std::lock_guard lock(g_mutex);
  ++g_frames;
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  g_debris_epoch.fetch_add(1, std::memory_order_relaxed);
  if (prepass) {
    std::string passes;
    {
      std::lock_guard debris(g_debris_mutex);
      for (int p = 1; p <= 5; ++p)
        passes += fmt::format(" {}: depth-only {:.0f}, colour {:.0f};", p, double(g_pass_depth[p]) / double(g_frames),
                              double(g_pass_colour[p]) / double(g_frames));
      REXLOG_INFO("[prepass] 10 s, {} frames: pieces' depth-only entries left out {:.0f} a frame, learned {}, keys "
                  "seen both ways {}; the pieces' entries drawn, a frame, by pass function:{}",
                  g_frames, double(g_prepass_skipped) / double(g_frames), g_prepass_learned, g_prepass_conflicts,
                  passes);
      g_prepass.clear();
      g_prepass_skipped = g_prepass_learned = g_prepass_conflicts = 0;
      for (int p = 0; p < 6; ++p) g_pass_depth[p] = g_pass_colour[p] = 0;
    }
  }
  if (skip) {
    uint64_t skipped, learned;
    {
      std::lock_guard debris(g_debris_mutex);
      skipped = g_skipped;
      learned = g_learned;
      g_skipped = g_learned = 0;
    }
    REXLOG_INFO("[shadow] 10 s, {} frames: pieces' shadow entries left out {:.0f} a frame, learned {}", g_frames,
                double(skipped) / double(g_frames), learned);
  }
  if (!on) {
    g_frames = 0;
    return;
  }

  const double f = double(g_frames);
  std::string line;
  for (const auto& [k, b] : g_shadow)
    line += fmt::format(" list {:X} mesh {:X} ib {:X}: {:.0f} a frame, {:.2f} ms a frame;", k >> 8, (k >> 4) & 0xF,
                        k & 0xF, double(b.calls) / f, double(b.ns) / f / 1e6);
  REXLOG_INFO("[shadow] 10 s, {} frames: game entries into the shadow map by buffer region (top nibble):{} other "
              "passes {:.0f} a frame, {:.2f} ms a frame",
              g_frames, line.empty() ? std::string(" none") : line, double(g_other.calls) / f,
              double(g_other.ns) / f / 1e6);
  g_shadow.clear();
  g_other = Bucket{};
  g_frames = 0;
}

// mgr_skip_debris_prepass_entries: the pass functions that run the render list loop (sub_82C38B38), numbered.
#define MGR_PASS_HOOK(fn, n)                                       \
  REX_EXTERN(__imp__##fn);                                         \
  REX_HOOK_RAW(fn) {                                               \
    static const int prepass = REXCVAR_GET(mgr_skip_debris_prepass_entries); \
    if (!prepass) {                                                \
      __imp__##fn(ctx, base);                                      \
      return;                                                      \
    }                                                              \
    const uint32_t saved = t_pass;                                 \
    t_pass = n;                                                    \
    __imp__##fn(ctx, base);                                        \
    t_pass = saved;                                                \
  }
MGR_PASS_HOOK(sub_82C38E10, 1)
MGR_PASS_HOOK(sub_82C38C68, 2)
MGR_PASS_HOOK(sub_82C38CE8, 3)
MGR_PASS_HOOK(sub_82C38BD8, 4)
MGR_PASS_HOOK(sub_82C62E98, 5)
