// Switch 2 (2026-12-15, chantier 1: native rewrites of the game's hot functions). Test AF sampled, in heavy Blade
// Mode, small helpers the whole game calls:
//   sub_823137C0  memcpy (r3 dst, r4 src, r5 bytes; returns r3): 1,223 call sites, 4.7 % of the draw thread.
//   sub_82311010  sin(double) and sub_823110F0 cos(double): range reduction by pi/2 and an odd/even polynomial, the
//                 constants in a table at 0x836428D0.
//   sub_828DF8A8  Euler angles (three floats, r4) to a quaternion (r3), through three sin and three cos: 6.1 % of the
//                 logic thread on its own.
// The recompiled versions read every constant from guest memory (byte-swapped) and keep their temporaries on the
// guest stack. The ones below do the same arithmetic in the same order, with the recompiler's own helpers (fctid,
// fctidz, GeZeroAnyMode) and its float roundings (double products rounded to float, double fma rounded to float), so
// they give the same bits. mgr_native_trig = 2 runs both and counts the results that differ ([native] in the log).
#include <atomic>
#include "mgr_bs.h"
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/ppc/diet_ops.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(mgr_native_memcpy, false, "MGR",
                    "The game's memcpy (sub_823137C0) as a host memcpy (same bytes; overlapping or region-crossing "
                    "copies still go through the game's)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(mgr_native_trig, 0, "MGR",
                     "The game's sin, cos (sub_82311010, sub_823110F0) and Euler-to-quaternion (sub_828DF8A8) in host "
                     "code giving the same bits. 0 = off, 1 = on, 2 = both, the differences counted in the log")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#pragma clang fp contract(off)

namespace {

inline uint64_t L64(const uint8_t* base, uint32_t a) {
  uint64_t v;
  std::memcpy(&v, base + a + rex::memory::detail::PhysicalHostOffset(a), 8);
  return __builtin_bswap64(v);
}
inline uint32_t L32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a + rex::memory::detail::PhysicalHostOffset(a), 4);
  return __builtin_bswap32(v);
}
inline void S32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + a + rex::memory::detail::PhysicalHostOffset(a), &v, 4);
}
inline double D(uint64_t bits) { return std::bit_cast<double>(bits); }
inline float LF(const uint8_t* base, uint32_t a) { return std::bit_cast<float>(L32(base, a)); }

// The table at 0x836428D0 (T) as the two functions read it, plus 1.0 at 0x82000948 and the out-of-range answer at
// 0x83642BE8. Read once: it is in the executable's read-only data.
struct TrigTable {
  double d0, d8, d16, d40, d48, d56, d64, d72, d80, d88, d96, d104, d112, one, big;
  double s24, s28, s32, s36;  // floats, as the code widens them
};
TrigTable g_t;
// Test AM2 (2026-12-16): with std::call_once here (the toolchain's may take pthread_once's lock at every call, up to
// 450,000 a second from several threads) the game thread went from ~13 to 25 ms a frame. A flag read now.
std::atomic<bool> g_t_ready{false};
std::mutex g_t_mutex;
void FillTable(const uint8_t* base);
inline const TrigTable& Table(const uint8_t* base) {
  if (!g_t_ready.load(std::memory_order_acquire)) [[unlikely]] {
    std::lock_guard lock(g_t_mutex);
    if (!g_t_ready.load(std::memory_order_relaxed)) {
      FillTable(base);
      g_t_ready.store(true, std::memory_order_release);
    }
  }
  return g_t;
}
void FillTable(const uint8_t* base) {
  {
    constexpr uint32_t T = 0x836428D0;
    g_t.d0 = D(L64(base, T + 0));
    g_t.d8 = D(L64(base, T + 8));
    g_t.d16 = D(L64(base, T + 16));
    g_t.d40 = D(L64(base, T + 40));
    g_t.d48 = D(L64(base, T + 48));
    g_t.d56 = D(L64(base, T + 56));
    g_t.d64 = D(L64(base, T + 64));
    g_t.d72 = D(L64(base, T + 72));
    g_t.d80 = D(L64(base, T + 80));
    g_t.d88 = D(L64(base, T + 88));
    g_t.d96 = D(L64(base, T + 96));
    g_t.d104 = D(L64(base, T + 104));
    g_t.d112 = D(L64(base, T + 112));
    g_t.one = D(L64(base, 0x82000948));
    g_t.big = D(L64(base, 0x83642BE8));
    g_t.s24 = double(LF(base, T + 24));
    g_t.s28 = double(LF(base, T + 28));
    g_t.s32 = double(LF(base, T + 32));
    g_t.s36 = double(LF(base, T + 36));
  }
}

inline double Poly(const TrigTable& t, double r) {
  const double z = r * r;
  double p = std::fma(t.d112, z, t.d104);
  p = std::fma(p, z, t.d96);
  p = std::fma(p, z, t.d88);
  p = std::fma(p, z, t.d80);
  p = std::fma(p, z, t.d72);
  p = std::fma(p, z, t.d64);
  p = std::fma(p, z, t.d56);
  p = std::fma(p, z, t.one);
  return p * r;
}
inline double Neg(double v) { return std::bit_cast<double>(std::bit_cast<uint64_t>(v) ^ 0x8000000000000000ull); }

// sub_82311010.
double Sin(const TrigTable& t, double x) {
  const double a = std::bit_cast<double>(std::bit_cast<uint64_t>(x) & ~0x8000000000000000ull);
  const double n = double(rex::ppc::fctid(t.d8 * a));
  const double sign = rex::ppc::GeZeroAnyMode(x) ? t.s28 : t.s32;
  const double r1 = -std::fma(t.d40, n, -a);
  const bool odd = (rex::ppc::fctidz(n) & 1) != 0;
  const double r = -std::fma(t.d48, n, -r1);
  double v = Poly(t, r);
  if (odd) v = Neg(v);
  const double result = v * sign;
  if (std::bit_cast<uint64_t>(a) == 0) return x;
  return rex::ppc::GeZeroAnyMode(a - t.d16) ? t.big : result;
}

// sub_823110F0.
double Cos(const TrigTable& t, double x) {
  const double a = std::bit_cast<double>(std::bit_cast<uint64_t>(x) & ~0x8000000000000000ull);
  const double shifted = t.d0 + a;
  const double n = double(rex::ppc::fctid(t.d8 * shifted));
  const double m = n - t.s36;
  const bool odd = (rex::ppc::fctidz(n) & 1) != 0;
  const double r1 = -std::fma(t.d40, m, -a);
  const double r = -std::fma(t.d48, m, -r1);
  double v = Poly(t, r);
  if (odd) v = Neg(v);
  if (a == t.s24) return t.s28;
  return rex::ppc::GeZeroAnyMode(shifted - t.d16) ? t.big : v;
}

inline double F(double v) { return double(float(v)); }

// sub_828DF8A8: the four floats at out and the f1 it leaves.
double EulerToQuat(const TrigTable& t, uint8_t* base, uint32_t out, uint32_t in) {
  const double k = double(LF(base, 0x8217F100));
  const double x = double(LF(base, in + 0)), y = double(LF(base, in + 4)), z = double(LF(base, in + 8));
  const double s1 = F(Sin(t, F(x * k))), s2 = F(Sin(t, F(y * k))), s3 = F(Sin(t, F(z * k)));
  const double c1 = F(Cos(t, F(x * k))), c2 = F(Cos(t, F(y * k))), c3 = F(Cos(t, F(z * k)));
  const double f7 = F(c1 * s3), f6 = F(c2 * s3), f5 = F(c2 * c1), f4 = F(s3 * s2);
  const double f3 = F(c3 * c2), f2 = F(c3 * s2), f1 = F(f7 * s2), f0 = F(c3 * c1);
  const double f13 = F(f6 * s1), f12 = F(f3 * c1), f11 = F(f2 * s1);
  S32(base, out + 0, std::bit_cast<uint32_t>(float(F(std::fma(f3, s1, -f1)))));
  S32(base, out + 4, std::bit_cast<uint32_t>(float(F(std::fma(f0, s2, f13)))));
  S32(base, out + 12, std::bit_cast<uint32_t>(float(F(std::fma(f4, s1, f12)))));
  S32(base, out + 8, std::bit_cast<uint32_t>(float(F(std::fma(f5, s3, -f11)))));
  return f1;
}

std::atomic<uint64_t> g_checked{0}, g_differ{0};
std::atomic<uint32_t> g_logged{0};
void Differ(const char* what, uint64_t in, uint64_t native, uint64_t game) {
  g_differ.fetch_add(1, std::memory_order_relaxed);
  if (g_logged.fetch_add(1, std::memory_order_relaxed) < 8)
    REXLOG_WARN("[native] {} differs: input {:016X}, ours {:016X}, the game's {:016X}", what, in, native, game);
}

inline int TrigMode() {
  static const int mode = REXCVAR_GET(mgr_native_trig);
  return mode;
}

}  // namespace

REX_EXTERN(__imp__sub_823137C0);
REX_HOOK_RAW(sub_823137C0) {
  static const bool on = REXCVAR_GET(mgr_native_memcpy);
  const uint32_t n = ctx.r5.u32;
  if (!on || n == 0) {
    __imp__sub_823137C0(ctx, base);
    return;
  }
  const uint32_t d = ctx.r3.u32, s = ctx.r4.u32;
  const uint32_t d_last = d + (n - 1), s_last = s + (n - 1);
  using rex::memory::detail::PhysicalHostOffset;
  // The same view at both ends (the 0xC0000000 and 0xE0000000 views fold onto the physical memory differently).
  if (d_last < d || s_last < s || PhysicalHostOffset(d) != PhysicalHostOffset(d_last) ||
      PhysicalHostOffset(s) != PhysicalHostOffset(s_last)) {
    __imp__sub_823137C0(ctx, base);
    return;
  }
  uint8_t* to = base + d + PhysicalHostOffset(d);
  const uint8_t* from = base + s + PhysicalHostOffset(s);
  if (to < from + n && from < to + n) {  // overlapping: the game's forward copy, whatever it gives
    __imp__sub_823137C0(ctx, base);
    return;
  }
  if (mgr_bs::In(mgr_bs::Memory)) mgr_bs::CountCopy(n);
  std::memcpy(to, from, n);  // r3 (the destination) is the return value already
}

REX_EXTERN(__imp__sub_82311010);
REX_HOOK_RAW(sub_82311010) {
  const int mode = TrigMode();
  if (!mode) {
    __imp__sub_82311010(ctx, base);
    return;
  }
  ctx.fpscr.disableFlushMode();
  const double x = ctx.f1.f64;
  const double ours = Sin(Table(base), x);
  if (mode == 2) {
    __imp__sub_82311010(ctx, base);
    g_checked.fetch_add(1, std::memory_order_relaxed);
    if (ctx.f1.u64 != std::bit_cast<uint64_t>(ours))
      Differ("sin", std::bit_cast<uint64_t>(x), std::bit_cast<uint64_t>(ours), ctx.f1.u64);
    return;
  }
  ctx.f1.f64 = ours;
}

REX_EXTERN(__imp__sub_823110F0);
REX_HOOK_RAW(sub_823110F0) {
  const int mode = TrigMode();
  if (!mode) {
    __imp__sub_823110F0(ctx, base);
    return;
  }
  ctx.fpscr.disableFlushMode();
  const double x = ctx.f1.f64;
  const double ours = Cos(Table(base), x);
  if (mode == 2) {
    __imp__sub_823110F0(ctx, base);
    g_checked.fetch_add(1, std::memory_order_relaxed);
    if (ctx.f1.u64 != std::bit_cast<uint64_t>(ours))
      Differ("cos", std::bit_cast<uint64_t>(x), std::bit_cast<uint64_t>(ours), ctx.f1.u64);
    return;
  }
  ctx.f1.f64 = ours;
}

REX_EXTERN(__imp__sub_828DF8A8);
REX_HOOK_RAW(sub_828DF8A8) {
  const int mode = TrigMode();
  if (!mode) {
    __imp__sub_828DF8A8(ctx, base);
    return;
  }
  ctx.fpscr.disableFlushMode();
  const uint32_t out = ctx.r3.u32, in = ctx.r4.u32;
  if (mode == 2) {
    // Ours into a copy of the output words, then the game's; the same input (the output never overlaps it here:
    // checked).
    uint32_t game[4], ours[4];
    const uint32_t saved[4] = {L32(base, out), L32(base, out + 4), L32(base, out + 8), L32(base, out + 12)};
    const bool overlap = in < out + 16 && out < in + 12;
    if (overlap) {
      __imp__sub_828DF8A8(ctx, base);
      return;
    }
    const double f1 = EulerToQuat(Table(base), base, out, in);
    for (int i = 0; i < 4; ++i) {
      ours[i] = L32(base, out + 4 * i);
      S32(base, out + 4 * i, saved[i]);
    }
    __imp__sub_828DF8A8(ctx, base);
    for (int i = 0; i < 4; ++i) game[i] = L32(base, out + 4 * i);
    g_checked.fetch_add(1, std::memory_order_relaxed);
    for (int i = 0; i < 4; ++i)
      if (game[i] != ours[i]) {
        Differ("quaternion word", i, ours[i], game[i]);
        break;
      }
    if (ctx.f1.u64 != std::bit_cast<uint64_t>(f1)) Differ("quaternion f1", 0, std::bit_cast<uint64_t>(f1), ctx.f1.u64);
    return;
  }
  ctx.f1.f64 = EulerToQuat(Table(base), base, out, in);
}

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame: the verify mode's count every 10 s.
void MgrNativeUtilsTick() {
  if (TrigMode() != 2) return;
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  REXLOG_INFO("[native] 10 s: sin, cos and quaternions checked {}, different {}",
              g_checked.exchange(0, std::memory_order_relaxed), g_differ.exchange(0, std::memory_order_relaxed));
}

// Chantier 1, step 2 (2026-12-16): test AF put sub_82C370F8 at 30 % of the logic thread in the worst seconds. It is
// the skeleton update: r3 a node list (+0 the nodes, 176 bytes each; +8 their count, s16), r4 the parent node, r5
// its matrix; each node gets its rotation from its Euler angles (sub_828DF8A8) and its world matrix from
// sub_82C358A8 (quaternion to matrix, scale, times the parent's). Its caller is sub_82C37C58. Before rewriting it,
// mgr_skeleton_census measures what it costs a frame: calls, nodes, time inside both functions ([skeleton]).
REXCVAR_DEFINE_BOOL(mgr_skeleton_census, false, "MGR/Diagnostics",
                    "Measure the skeleton update (sub_82C37C58 and sub_82C370F8): calls, nodes and time a frame, "
                    "logged every 10 s as [skeleton]")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82C370F8);
REX_EXTERN(__imp__sub_82C37C58);

namespace {
std::atomic<uint64_t> g_sk_list_calls{0}, g_sk_nodes{0}, g_sk_list_ns{0};
std::atomic<uint64_t> g_sk_outer_calls{0}, g_sk_outer_ns{0};
thread_local int t_sk_depth = 0;  // sub_82C37C58 may nest: time only the outermost
std::atomic<uint64_t> g_sk_frame_ns{0};  // outer time this frame, for the worst frame
uint64_t g_sk_worst_ns = 0, g_sk_frames = 0;

bool SkeletonCensusOn() {
  static const bool on = REXCVAR_GET(mgr_skeleton_census);
  return on;
}
uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}
}  // namespace

#include "mgr_bp.inc"

REX_HOOK_RAW(sub_82C370F8) {
  if (bp::active && ctx.r4.u32 == bp::active->object && ctx.r3.u32 == ctx.r4.u32 + 832) {
    bp::List(ctx, base);
    return;
  }
  if (!SkeletonCensusOn()) [[likely]] {
    __imp__sub_82C370F8(ctx, base);
    return;
  }
  const uint32_t list = ctx.r3.u32;
  const int16_t count = int16_t(__builtin_bswap16(
      *reinterpret_cast<const uint16_t*>(base + list + 8 + rex::memory::detail::PhysicalHostOffset(list))));
  const uint64_t t0 = NowNs();
  __imp__sub_82C370F8(ctx, base);
  g_sk_list_ns.fetch_add(NowNs() - t0, std::memory_order_relaxed);
  g_sk_list_calls.fetch_add(1, std::memory_order_relaxed);
  if (count > 0) g_sk_nodes.fetch_add(uint64_t(count), std::memory_order_relaxed);
}

REX_HOOK_RAW(sub_82C37C58) {
  if (bp::active && ctx.r3.u32 == bp::active->object) {
    auto &part = bp::active->parts[bp::active->phase];
    ++part.calls;
    const auto start = NowNs();
    __imp__sub_82C37C58(ctx, base);
    part.ns += NowNs() - start;
    return;
  }
  if (!SkeletonCensusOn()) [[likely]] {
    __imp__sub_82C37C58(ctx, base);
    return;
  }
  if (t_sk_depth++ != 0) {
    __imp__sub_82C37C58(ctx, base);
    --t_sk_depth;
    return;
  }
  const uint64_t t0 = NowNs();
  __imp__sub_82C37C58(ctx, base);
  const uint64_t dt = NowNs() - t0;
  --t_sk_depth;
  g_sk_outer_ns.fetch_add(dt, std::memory_order_relaxed);
  g_sk_frame_ns.fetch_add(dt, std::memory_order_relaxed);
  g_sk_outer_calls.fetch_add(1, std::memory_order_relaxed);
}

// Called once a game frame (mgr_me_hooks.cpp, the Swap hook).
void MgrSkeletonCensusTick() {
  bp::Tick();
  if (!SkeletonCensusOn()) return;
  const uint64_t frame = g_sk_frame_ns.exchange(0, std::memory_order_relaxed);
  if (frame > g_sk_worst_ns) g_sk_worst_ns = frame;
  ++g_sk_frames;
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  const double frames = double(g_sk_frames ? g_sk_frames : 1);
  const uint64_t lc = g_sk_list_calls.exchange(0, std::memory_order_relaxed);
  const uint64_t nodes = g_sk_nodes.exchange(0, std::memory_order_relaxed);
  const uint64_t lns = g_sk_list_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t oc = g_sk_outer_calls.exchange(0, std::memory_order_relaxed);
  const uint64_t ons = g_sk_outer_ns.exchange(0, std::memory_order_relaxed);
  REXLOG_INFO("[skeleton] 10 s, {} frames: a frame {:.0f} skeleton updates (sub_82C37C58) {:.2f} ms, worst frame "
              "{:.2f} ms; {:.0f} node lists (sub_82C370F8) {:.0f} nodes {:.2f} ms ({:.0f} ns a node)",
              g_sk_frames, double(oc) / frames, double(ons) / frames / 1e6, double(g_sk_worst_ns) / 1e6,
              double(lc) / frames, double(nodes) / frames, double(lns) / frames / 1e6,
              nodes ? double(lns) / double(nodes) : 0.0);
  g_sk_worst_ns = 0;
  g_sk_frames = 0;
}
