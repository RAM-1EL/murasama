// Switch 2 (2026-12-16, mgr_filter_once): an enemy's collision settings applied once, not after each one.
//
// Test BL: the long frames of a Blade Mode are the game making a whole new enemy for what is left of the one cut
// (sub_82BABC98, 4 to 10 ms for Em0030 and Em0010), and 60 to 77 % of that is sub_82450500: Havok's update of a body's
// collision filter, which asks the broad phase for every body near it and sorts out which pairs may touch. The enemy's
// setup sets 5 to 11 filter words in a row on its whole ragdoll (sub_82CDD988, 82CDDCB8, 82CDDA98, 82CDD620 and two
// virtuals, sub_82CD9298 and 82CD8F38), and each one runs that update for each body again. Only the last word's update
// can matter: the calls follow each other with nothing but register loads between them.
//
// So from the setup function's sub_82CDE0C0 (which starts the run) to the run's last setter, the bodies to update are
// noted instead, and each is updated once at the end, all words set, with Havok's world lock held throughout.
// The guest code keeps no return address here, so a setter cannot tell it is the last: the runs below were read from
// the game's code (24 setup functions with one run each, same object, constant arguments). A call that is not the one
// expected ends the run at once, with its updates done; so does leaving the setup function.
#include "generated/default/sa2_init.h"

#include <atomic>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(mgr_filter_once, true, "MGR",
                    "An enemy being made has its bodies' collision filters updated once, after all its settings, "
                    "instead of after each one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82450500);
REX_EXTERN(__imp__sub_822708E8);  // takes Havok's world lock (counted by thread)
REX_EXTERN(__imp__sub_82270888);  // gives it back

namespace {

enum Setter : uint8_t { kA, kB, kC, kD };  // sub_82CDD988, sub_82CDDCB8, sub_82CDDA98, sub_82CDD620
struct Step {
  Setter setter;
  uint32_t value;
};
struct Run {
  int count;
  Step steps[9];
};
constexpr Run kRuns[] = {
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82ADC180
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x100u}, {kA, 0x80u}, {kA, 0x40u}, {kC, 0x40000u}, {kD, 0x100u}}},  // sub_82B1E030
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82B2EF78
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82B2F620
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kD, 0x10000u}}},  // sub_82B63098
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82D2DA58
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82D42F30
    {4, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_82D4AE48
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82D81ED0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82D99038
    {2, {{kA, 0x80000000u}, {kA, 0x40u}}},  // sub_82DA41A0
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82DBDFB8
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82DBE490
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82DD49C0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82DD8EC0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82E0A150
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // sub_82E53300
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82E67860
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // sub_82E79380
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_82EBEC30
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82EC2860
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82ECB0A0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82EFFF28
    {2, {{kA, 0x80000000u}, {kA, 0x20u}}},  // sub_82F00B18
};

constexpr int kMaxBodies = 96;
struct Window {
  const Run *run = nullptr;
  uint32_t object = 0;  // the ragdoll, 0 = the run has not started (or is over)
  int next = 0;         // the step expected
  bool in_setter = false, locked = false, over = false;  // over: the one run is done
  int bodies = 0;
  uint32_t world[kMaxBodies], body[kMaxBodies];
  uint32_t left_out = 0;
};
thread_local Window *t_window = nullptr;

std::atomic<uint32_t> g_runs{0}, g_asked{0}, g_done{0}, g_broken{0};

bool On() {
  static const bool on = REXCVAR_GET(mgr_filter_once);
  return on;
}

// The arguments of a hooked call survive the game functions run around it.
struct KeepArguments {
  PPCContext &ctx;
  const uint64_t r3, r4, r5, r6;
  explicit KeepArguments(PPCContext &c) : ctx(c), r3(c.r3.u64), r4(c.r4.u64), r5(c.r5.u64), r6(c.r6.u64) {}
  ~KeepArguments() { ctx.r3.u64 = r3, ctx.r4.u64 = r4, ctx.r5.u64 = r5, ctx.r6.u64 = r6; }
};

// The end of a run: each noted body's one update, then the lock back.
void Finish(Window &w, PPCContext &ctx, uint8_t *base) {
  w.object = 0;
  w.in_setter = false;
  if (!w.locked)
    return;
  KeepArguments keep(ctx);
  for (int i = 0; i < w.bodies; ++i) {
    ctx.r3.u64 = w.world[i];
    ctx.r4.u64 = w.body[i];
    ctx.r5.u64 = 0;
    ctx.r6.u64 = 1;
    __imp__sub_82450500(ctx, base);
  }
  g_runs.fetch_add(1, std::memory_order_relaxed);
  g_asked.fetch_add(w.left_out, std::memory_order_relaxed);
  g_done.fetch_add(uint32_t(w.bodies), std::memory_order_relaxed);
  w.bodies = 0;
  w.left_out = 0;
  w.locked = false;
  __imp__sub_82270888(ctx, base);
}

void Setup(PPCContext &ctx, uint8_t *base, const Run &run, void (*original)(PPCContext &, uint8_t *)) {
  if (!On()) {
    original(ctx, base);
    return;
  }
  Window w;
  w.run = &run;
  Window *const outer = t_window;
  t_window = &w;
  original(ctx, base);
  if (w.object) {  // never, if the table is right
    g_broken.fetch_add(1, std::memory_order_relaxed);
    Finish(w, ctx, base);
  }
  t_window = outer;
}

void Note(Window &w, PPCContext &ctx, uint8_t *base, void (*original)(PPCContext &, uint8_t *)) {
  if (!w.locked) {
    KeepArguments keep(ctx);
    const uint32_t stack = ctx.r1.u32;
    ctx.r1.u32 = stack - 96;
    REX_STORE_U32(ctx.r1.u32, stack);
    ctx.r3.u64 = ctx.r1.u32 + 80;
    __imp__sub_822708E8(ctx, base);
    ctx.r1.u32 = stack;
    w.locked = true;
  }
  w.in_setter = true;
  original(ctx, base);
  w.in_setter = false;
}

void Set(PPCContext &ctx, uint8_t *base, Setter setter, void (*original)(PPCContext &, uint8_t *)) {
  Window *const w = t_window;
  if (!w || !w->object) {
    original(ctx, base);
    return;
  }
  const Step &step = w->run->steps[w->next];
  if (ctx.r3.u32 != w->object || setter != step.setter || ctx.r4.u32 != step.value) {
    g_broken.fetch_add(1, std::memory_order_relaxed);
    Finish(*w, ctx, base);
    original(ctx, base);
    return;
  }
  Note(*w, ctx, base, original);
  if (++w->next == w->run->count) {
    Finish(*w, ctx, base);
    w->over = true;  // another object's sub_82CDE0C0 may follow (what the enemy carries): not a run
  }
}

// The two virtual setters, between the run's start and its first step.
void SetVirtual(PPCContext &ctx, uint8_t *base, void (*original)(PPCContext &, uint8_t *)) {
  Window *const w = t_window;
  if (w && w->object && w->next == 0 && ctx.r3.u32 == w->object)
    Note(*w, ctx, base, original);
  else
    original(ctx, base);
}

}  // namespace

// The update itself: (world, body, 0 = look at the pairs again, 1 = the shape collections too) is what the setters ask.
REX_HOOK_RAW(sub_82450500) {
  Window *const w = t_window;
  if (!w || !w->in_setter || ctx.r5.u32 != 0 || ctx.r6.u32 != 1) {
    __imp__sub_82450500(ctx, base);
    return;
  }
  const uint32_t world = ctx.r3.u32, body = ctx.r4.u32;
  for (int i = 0; i < w->bodies; ++i)
    if (w->body[i] == body && w->world[i] == world) {
      ++w->left_out;
      return;
    }
  if (w->bodies == kMaxBodies) {
    __imp__sub_82450500(ctx, base);
    return;
  }
  w->world[w->bodies] = world;
  w->body[w->bodies++] = body;
  ++w->left_out;
}

REX_EXTERN(__imp__sub_82CDE0C0);
REX_HOOK_RAW(sub_82CDE0C0) {
  Window *const w = t_window;
  const uint32_t object = ctx.r3.u32;
  if (w && w->object)
    Finish(*w, ctx, base);
  __imp__sub_82CDE0C0(ctx, base);
  if (w && !w->over) {
    w->object = object;
    w->next = 0;
  }
}

#define MGR_SET_HOOK(fn, setter) \
  REX_EXTERN(__imp__##fn);       \
  REX_HOOK_RAW(fn) { Set(ctx, base, setter, __imp__##fn); }
#define MGR_VIRTUAL_HOOK(fn) \
  REX_EXTERN(__imp__##fn);   \
  REX_HOOK_RAW(fn) { SetVirtual(ctx, base, __imp__##fn); }
#define MGR_SETUP_HOOK(fn, run) \
  REX_EXTERN(__imp__##fn);      \
  REX_HOOK_RAW(fn) { Setup(ctx, base, kRuns[run], __imp__##fn); }

MGR_SET_HOOK(sub_82CDD988, kA)
MGR_SET_HOOK(sub_82CDDCB8, kB)
MGR_SET_HOOK(sub_82CDDA98, kC)
MGR_SET_HOOK(sub_82CDD620, kD)
MGR_VIRTUAL_HOOK(sub_82CD9298)
MGR_VIRTUAL_HOOK(sub_82CD8F38)
MGR_SETUP_HOOK(sub_82ADC180, 0)
MGR_SETUP_HOOK(sub_82B1E030, 1)
MGR_SETUP_HOOK(sub_82B2EF78, 2)
MGR_SETUP_HOOK(sub_82B2F620, 3)
MGR_SETUP_HOOK(sub_82B63098, 4)
MGR_SETUP_HOOK(sub_82D2DA58, 5)
MGR_SETUP_HOOK(sub_82D42F30, 6)
MGR_SETUP_HOOK(sub_82D4AE48, 7)
MGR_SETUP_HOOK(sub_82D81ED0, 8)
MGR_SETUP_HOOK(sub_82D99038, 9)
MGR_SETUP_HOOK(sub_82DA41A0, 10)
MGR_SETUP_HOOK(sub_82DBDFB8, 11)
MGR_SETUP_HOOK(sub_82DBE490, 12)
MGR_SETUP_HOOK(sub_82DD49C0, 13)
MGR_SETUP_HOOK(sub_82DD8EC0, 14)
MGR_SETUP_HOOK(sub_82E0A150, 15)
MGR_SETUP_HOOK(sub_82E53300, 16)
MGR_SETUP_HOOK(sub_82E67860, 17)
MGR_SETUP_HOOK(sub_82E79380, 18)
MGR_SETUP_HOOK(sub_82EBEC30, 19)
MGR_SETUP_HOOK(sub_82EC2860, 20)
MGR_SETUP_HOOK(sub_82ECB0A0, 21)
MGR_SETUP_HOOK(sub_82EFFF28, 22)
MGR_SETUP_HOOK(sub_82F00B18, 23)

// Every 10 s, from mgr_cut_steps.cpp's report.
void MgrFilterOnceReport() {
  const uint32_t runs = g_runs.exchange(0), asked = g_asked.exchange(0), done = g_done.exchange(0),
                 broken = g_broken.exchange(0);
  if (runs || broken)
    REXLOG_INFO("[filter once] 10 s: {} runs, {} updates asked, {} done; {} runs not as expected", runs, asked, done,
                broken);
}
