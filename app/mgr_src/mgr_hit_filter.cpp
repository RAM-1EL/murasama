// Switch 2 (2026-12-17, mgr_hit_filter): Havok is not asked about bodies whose answer the game would throw away.
//
// Console profile of the DLC's Sam fight (mgr_149): 19 to 31 % of the long frames' game thread is sub_82927310, one
// collision volume's search for what it touches (70 volumes a frame at rest, 110 to 170 once an enemy is cut, each in
// the middle of the pieces: 1300 to 1600 touches a frame, mgr_151), against 3 to 5 % in the base game's fights.
// What becomes of those touches, from the counts of the update's own PGO session (mgr_145, gcov on the translated
// code): of 2 977 942, 2 934 198 (98.5 %) come from volumes that carry no attack description (owner +888: null once
// cast by sub_822E1CF8), and not one of these went past the checks at 82927C80 and 82927D68: nothing is done with them,
// after Havok's test of the two shapes, the direction from one centre to the other and the attacker's own matrix.
//
// Those checks only read the volume and the body, so they are done here before Havok's test, body by body. For a volume
// without a description and without flag 1 (+72), a touch matters only if it pushes the body: properties (+12) with +24
// set and without flag 0x2000 (+48). Everything else is left to the game: volumes with a description or the flag, and
// the bodies that get pushed. The order of the bodies tested stays the game's.
// Offsets read in the 0.0.4.4 listing of sub_82927310 and sub_824738B8 (the phantom's loop over the bodies near it).
#include "generated/default/sa2_init.h"

#include <atomic>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(mgr_hit_filter, true, "MGR",
                    "A collision volume that carries no attack skips the bodies whose touch the game would ignore "
                    "before Havok's test, not after")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82927310);
REX_EXTERN(__imp__sub_824738B8);
REX_EXTERN(__imp__sub_822E1CF8);  // the attack's description, as its own class or null (reads only)

uint64_t MgrNowNs();  // mgr_cut_steps.cpp

namespace {

bool On() {
  static const bool on = REXCVAR_GET(mgr_hit_filter);
  return on;
}

constexpr uint32_t kFrame = 1312;     // sub_82927310's stack frame
constexpr uint32_t kCollector = 656;  // in it, what Havok's test writes the touches to

struct Search {
  uint32_t volume = 0, collector = 0;
};
thread_local Search t_search;

struct Totals {
  std::atomic<uint64_t> searches{0}, quiet{0}, bodies{0}, skipped{0}, ns{0};
} g;
void Add(std::atomic<uint64_t> &a, uint64_t n) { a.fetch_add(n, std::memory_order_relaxed); }

// No description and no flag 1: the volume's touches can only push.
bool OnlyPushes(PPCContext &ctx, uint8_t *base, uint32_t volume) {
  if (REX_LOAD_U32(volume + 72) & 1)
    return false;
  const uint32_t owner = REX_LOAD_U32(volume);
  if (!owner)
    return false;
  const uint32_t given = REX_LOAD_U32(owner + 888);
  if (!given)
    return true;
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
  ctx.r3.u64 = given;
  __imp__sub_822E1CF8(ctx, base);
  const uint32_t info = ctx.r3.u32;
  ctx.r3.u64 = r3, ctx.r4.u64 = r4, ctx.r5.u64 = r5;
  return !info;
}
bool Pushed(uint8_t *base, uint32_t collidable) {
  const uint32_t body = collidable + uint32_t(int32_t(int8_t(REX_LOAD_U8(collidable + 16))));
  const uint32_t properties = REX_LOAD_U32(body + 12);
  return properties && REX_LOAD_U32(properties + 24) && !(REX_LOAD_U32(properties + 48) & 0x2000u);
}

}  // namespace

REX_HOOK_RAW(sub_82927310) {
  const Search outer = t_search;
  t_search = {ctx.r3.u32, ctx.r1.u32 - kFrame + kCollector};
  const uint64_t start = MgrNowNs();
  __imp__sub_82927310(ctx, base);
  Add(g.ns, MgrNowNs() - start);
  Add(g.searches, 1);
  t_search = outer;
}

// (phantom, collector, input or null): each body near the phantom (+336 the array, +340 the count, last first) goes to
// the test of its pair of shape types. Same loop, the useless bodies left out.
REX_HOOK_RAW(sub_824738B8) {
  const uint32_t phantom = ctx.r3.u32, collector = ctx.r4.u32;
  const Search search = t_search;
  if (!search.volume || collector != search.collector) {
    __imp__sub_824738B8(ctx, base);
    return;
  }
  const uint32_t count = REX_LOAD_U32(phantom + 340);
  Add(g.bodies, count);
  if (!On() || !OnlyPushes(ctx, base, search.volume)) {
    __imp__sub_824738B8(ctx, base);
    return;
  }
  Add(g.quiet, 1);
  const uint32_t input = ctx.r5.u32 ? ctx.r5.u32 : REX_LOAD_U32(REX_LOAD_U32(phantom + 8) + 112);
  const uint32_t dispatcher = REX_LOAD_U32(input);
  const uint32_t stack = ctx.r1.u32;
  ctx.r1.u32 = stack - 144;
  REX_STORE_U32(ctx.r1.u32, stack);
  uint32_t skipped = 0;
  for (int32_t i = int32_t(count) - 1; i >= 0; --i) {
    const uint32_t other = REX_LOAD_U32(REX_LOAD_U32(phantom + 336) + uint32_t(i) * 4);
    if (!Pushed(base, other)) {
      ++skipped;
      continue;
    }
    const uint32_t own_type = REX_LOAD_U8(REX_LOAD_U32(phantom + 16) + 8),
                   other_type = REX_LOAD_U8(REX_LOAD_U32(other) + 8);
    const uint32_t agent = REX_LOAD_U8(dispatcher + own_type * 35 + other_type + 416);
    const uint32_t test = REX_LOAD_U32(dispatcher + agent * 20 + 2876);
    ctx.r3.u64 = phantom + 16;
    ctx.r4.u64 = other;
    ctx.r5.u64 = input;
    ctx.r6.u64 = collector;
    REX_CALL_INDIRECT_FUNC(test);
  }
  ctx.r1.u32 = stack;
  Add(g.skipped, skipped);
}

// At each Swap (mgr_cut_steps.cpp): every 10 s, what the searches cost.
void MgrHitFilterFrame() {
  static uint64_t since = MgrNowNs();
  static uint32_t frames = 0;
  ++frames;
  const uint64_t now = MgrNowNs();
  if (now - since < 10000000000ull)
    return;
  const double n = frames;
  const uint64_t searches = g.searches.exchange(0), quiet = g.quiet.exchange(0), bodies = g.bodies.exchange(0),
                 skipped = g.skipped.exchange(0), ns = g.ns.exchange(0);
  since = now;
  frames = 0;
  if (searches)
    REXLOG_INFO("[hits] 10 s, a frame: {:.2f} ms in {:.1f} searches ({:.1f} of volumes without an attack), {:.1f} "
                "bodies near them, {:.1f} skipped",
                double(ns) / 1e6 / n, double(searches) / n, double(quiet) / n, double(bodies) / n,
                double(skipped) / n);
}
