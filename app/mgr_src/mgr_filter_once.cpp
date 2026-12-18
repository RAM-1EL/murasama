// Switch 2 (2026-12-16, mgr_filter_once): an enemy's collision settings applied once, not after each one.
//
// Test BL: the long frames of a Blade Mode are the game making a whole new enemy for what is left of the one cut
// (sub_82BDE4E8, 4 to 10 ms for Em0030 and Em0010), and 60 to 77 % of that is sub_8246DD48: Havok's update of a body's
// collision filter, which asks the broad phase for every body near it and sorts out which pairs may touch. The enemy's
// setup sets 5 to 11 filter words in a row on its whole ragdoll (sub_82D251A0, 82D254D0, 82D252B0, 82D24E38 and two
// virtuals, sub_82D20B08 and 82D207A8), and each one runs that update for each body again. Only the last word's update
// can matter: the calls follow each other with nothing but register loads between them.
//
// So from the setup function's sub_82D258D8 (which starts the run) to the run's last setter, the bodies to update are
// noted instead, and each is updated once at the end, all words set, with Havok's world lock held throughout.
// The guest code keeps no return address here, so a setter cannot tell it is the last: the runs below were read from
// the game's code (24 setup functions, 46 with the update's, one run each, same object, constant arguments). A call that is not the one
// expected ends the run at once, with its updates done; so does leaving the setup function.
//
// mgr_add_once (2026-12-17, t1.08): the run now starts where the ragdoll enters the world. mgr_158: the cut robot of the
// DLC's Sam chapter (Emc100, sub_82E44FD0) takes 6 to 16 ms, more at each cut. Stacks: 47 % is sub_82D28078 adding the
// bodies, mostly Havok making a collision agent (sub_8249CFD0) for each pair with the pieces around; 35 % is
// sub_82D258D8 turning the bodies to the keyframed motion, whose filter update finds that these pairs may not touch and
// destroys the agents (23 %). The run's last update looks at every pair of these bodies again (sub_8246DD48 asks the broad
// phase and makes the agents that are missing), so until it:
//  - a pair with one of the ragdoll's bodies gets no agent. The rest of what making it does is kept: the filter was asked
//    by the caller, and the two islands are merged (it wakes the pieces around up);
//  - sub_82D258D8's own updates are noted like the setters';
//  - the island of a body whose pairs were left out is marked to be split, as destroying an agent does.
// Havok's lock is held from the adding on, so no step sees the bodies without their pairs. Only where the setup calls
// sub_82D258D8 right after sub_82D28078 (43 of 46; tu-port/add_runs_check.py reads it in the code, and the frames).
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

REXCVAR_DEFINE_BOOL(mgr_add_once, true, "MGR",
                    "An enemy being made enters Havok's world without the collision pairs its next settings destroy "
                    "(needs mgr_filter_once)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_8246DD48);
REX_EXTERN(__imp__sub_8246E350);  // adds bodies to the world: (world, bodies, count, active)
REX_EXTERN(__imp__sub_8249CFD0);  // makes a pair's agent: (collidable, collidable, input)
REX_EXTERN(__imp__sub_82492238);  // merges two bodies' islands, later if the world is busy: (world, body, body)
REX_EXTERN(__imp__sub_82D28078);  // makes the ragdoll's bodies and adds them: 0 = nothing made
REX_EXTERN(__imp__sub_82280940);  // takes Havok's world lock (counted by thread)
REX_EXTERN(__imp__sub_822808E0);  // gives it back

namespace {

enum Setter : uint8_t { kA, kB, kC, kD };  // sub_82D251A0, sub_82D254D0, sub_82D252B0, sub_82D24E38
struct Step {
  Setter setter;
  uint32_t value;
};
struct Run {
  int count;
  Step steps[9];
};
constexpr Run kRuns[] = {
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82B07830
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x100u}, {kA, 0x80u}, {kA, 0x40u}, {kC, 0x40000u}, {kD, 0x100u}}},  // sub_82B49970
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82B5A380
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82B5AA28
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kD, 0x10000u}}},  // sub_82B8F780
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_83097328
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_830ACA10
    {4, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_830B49D8
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_830EBBA0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_83103168
    {2, {{kA, 0x80000000u}, {kA, 0x40u}}},  // sub_8310DE98
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_83127FD8
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_831284B0
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_8313EB50
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_83143088
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_831747C8
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // (then 0x8, new in the update, behind a test: left out) sub_831BDDF8
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_831D22B8
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // (then 0x10000, new in the update, after other calls: left out) sub_831E38A0
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_83229750
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_8322D390
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_83235C08
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_8326BB40
    {2, {{kA, 0x80000000u}, {kA, 0x20u}}},  // sub_8326C730
    // The update's own copies of the enemies (the DLC chapters have theirs), read the same way (t1.04).
    {3, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x20u}}},  // sub_82DB7D60
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82DC8900
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82DD6058
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82DEB558
    {4, {{kA, 0x80000000u}, {kA, 0x40u}, {kA, 0x100u}, {kD, 0x10000u}}},  // sub_82E00E00
    {4, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_82E27630
    {4, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kD, 0x10000u}}},  // (then 0x8 behind a test: left out) sub_82E44FD0
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // sub_82E62EB0
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}}},  // sub_82EA3A30
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82EB0D88
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x4000000u}}},  // sub_82EB1430
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82EE5A30
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x100u}, {kA, 0x80u}, {kA, 0x40u}, {kC, 0x40000u}, {kD, 0x100u}}},  // sub_82F25528
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82F34C40
    {5, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82F49858
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_82F52450
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}}},  // sub_82F7F720
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82FC4BF0
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_82FFB698
    {7, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x100u}, {kA, 0x80u}, {kA, 0x40u}, {kC, 0x40000u}, {kD, 0x100u}}},  // sub_83039CC0
    {9, {{kA, 0x80000000u}, {kA, 0x20u}, {kA, 0x40u}, {kB, 0x400000u}, {kC, 0x400000u}, {kD, 0x100u}, {kD, 0x10000u}, {kA, 0x100u}, {kA, 0x80u}}},  // sub_83052250
    {3, {{kA, 0x80000000u}, {kA, 0x20u}, {kD, 0x100u}}},  // sub_830CDEB8
};

// Each setup function's stack frame, to know its own call of sub_82D28078; 0: something is called before sub_82D258D8.
constexpr uint32_t kFrames[] = {432, 464, 128, 128, 0, 160, 336, 128, 176, 1072, 0, 160, 320, 224, 384, 704, 688, 544, 1072, 400, 496, 144, 144, 128, 352, 368, 176, 1072, 0, 720, 688, 1088, 400, 128, 128, 448, 464, 176, 1088, 720, 1056, 400, 448, 480, 656, 144};
static_assert(sizeof(kFrames) / sizeof(kFrames[0]) == sizeof(kRuns) / sizeof(kRuns[0]));

constexpr int kMaxBodies = 96;
struct Window {
  const Run *run = nullptr;
  uint32_t object = 0;  // the ragdoll, 0 = the run has not started (or is over)
  int next = 0;         // the step expected
  bool in_setter = false, locked = false, over = false;  // over: the one run is done
  int bodies = 0;
  uint32_t world[kMaxBodies], body[kMaxBodies];
  uint32_t left_out = 0;
  uint32_t adding_sp = 0;  // the guest stack pointer of the setup's own call of sub_82D28078, 0 = not this one
  bool adding = false;     // in it: the noted bodies' pairs wait
  bool pairs_left[kMaxBodies] = {};
};
thread_local Window *t_window = nullptr;

std::atomic<uint32_t> g_runs{0}, g_asked{0}, g_done{0}, g_broken{0}, g_pairs{0};

bool On() {
  static const bool on = REXCVAR_GET(mgr_filter_once);
  return on;
}
bool AddOn() {
  static const bool on = On() && REXCVAR_GET(mgr_add_once);
  return on;
}

// The body's place in the list (added if it is not there), -1 = full.
int Place(Window &w, uint32_t world, uint32_t body) {
  for (int i = 0; i < w.bodies; ++i)
    if (w.body[i] == body && w.world[i] == world)
      return i;
  if (w.bodies == kMaxBodies)
    return -1;
  w.world[w.bodies] = world;
  w.body[w.bodies] = body;
  w.pairs_left[w.bodies] = false;
  return w.bodies++;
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
    if (w.pairs_left[i]) {  // what sub_8246DD48 does with a pair it ends
      const uint32_t island = REX_LOAD_U32(w.body[i] + 200);
      if (island)
        REX_STORE_U8(island + 37, uint8_t((REX_LOAD_U8(island + 37) & 0x3F) | 0x40));
    }
    ctx.r3.u64 = w.world[i];
    ctx.r4.u64 = w.body[i];
    ctx.r5.u64 = 0;
    ctx.r6.u64 = 1;
    __imp__sub_8246DD48(ctx, base);
  }
  g_runs.fetch_add(1, std::memory_order_relaxed);
  g_asked.fetch_add(w.left_out, std::memory_order_relaxed);
  g_done.fetch_add(uint32_t(w.bodies), std::memory_order_relaxed);
  w.bodies = 0;
  w.left_out = 0;
  w.locked = false;
  __imp__sub_822808E0(ctx, base);
}

void Setup(PPCContext &ctx, uint8_t *base, const Run &run, void (*original)(PPCContext &, uint8_t *)) {
  if (!On()) {
    original(ctx, base);
    return;
  }
  Window w;
  w.run = &run;
  const uint32_t frame = kFrames[&run - kRuns];
  w.adding_sp = AddOn() && frame ? ctx.r1.u32 - frame : 0;
  Window *const outer = t_window;
  t_window = &w;
  original(ctx, base);
  if (w.object) {  // never, if the table is right
    g_broken.fetch_add(1, std::memory_order_relaxed);
    Finish(w, ctx, base);
  }
  if (w.locked)  // nor this
    Finish(w, ctx, base);
  t_window = outer;
}

void Lock(Window &w, PPCContext &ctx, uint8_t *base) {
  if (!w.locked) {
    KeepArguments keep(ctx);
    const uint32_t stack = ctx.r1.u32;
    ctx.r1.u32 = stack - 96;
    REX_STORE_U32(ctx.r1.u32, stack);
    ctx.r3.u64 = ctx.r1.u32 + 80;
    __imp__sub_82280940(ctx, base);
    ctx.r1.u32 = stack;
    w.locked = true;
  }
}

void Note(Window &w, PPCContext &ctx, uint8_t *base, void (*original)(PPCContext &, uint8_t *)) {
  Lock(w, ctx, base);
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
    w->over = true;  // another object's sub_82D258D8 may follow (what the enemy carries): not a run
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
REX_HOOK_RAW(sub_8246DD48) {
  Window *const w = t_window;
  if (!w || !w->in_setter || ctx.r5.u32 != 0 || ctx.r6.u32 != 1) {
    __imp__sub_8246DD48(ctx, base);
    return;
  }
  if (Place(*w, ctx.r3.u32, ctx.r4.u32) < 0) {
    __imp__sub_8246DD48(ctx, base);
    return;
  }
  ++w->left_out;
}

REX_HOOK_RAW(sub_82D28078) {
  Window *const w = t_window;
  if (!w || !w->adding_sp || ctx.r1.u32 != w->adding_sp || w->over || w->object || w->locked) {
    __imp__sub_82D28078(ctx, base);
    return;
  }
  w->adding_sp = 0;  // once
  Lock(*w, ctx, base);
  w->adding = true;
  __imp__sub_82D28078(ctx, base);
  w->adding = false;
  if (!ctx.r3.u32)  // sub_82D258D8 will not come
    Finish(*w, ctx, base);
}

REX_HOOK_RAW(sub_8246E350) {
  Window *const w = t_window;
  const uint32_t world = ctx.r3.u32, bodies = ctx.r4.u32, count = ctx.r5.u32;
  // World busy (+140): the adding is only put off, its pairs with it.
  if (w && w->adding && int32_t(count) > 0 && !REX_LOAD_U32(world + 140) && count <= uint32_t(kMaxBodies - w->bodies))
    for (uint32_t i = 0; i < count; ++i)
      Place(*w, world, REX_LOAD_U32(bodies + i * 4));
  __imp__sub_8246E350(ctx, base);
}

REX_HOOK_RAW(sub_8249CFD0) {
  Window *const w = t_window;
  if (!w || !w->adding) {
    __imp__sub_8249CFD0(ctx, base);
    return;
  }
  const auto owner = [&](uint32_t collidable) {
    return collidable + uint32_t(int32_t(int8_t(REX_LOAD_U8(collidable + 16))));
  };
  const uint32_t a = owner(ctx.r3.u32), b = owner(ctx.r4.u32);
  bool ours = false;
  for (int i = 0; i < w->bodies; ++i)
    if (w->body[i] == a || w->body[i] == b)
      ours = w->pairs_left[i] = true;
  if (!ours) {
    __imp__sub_8249CFD0(ctx, base);
    return;
  }
  g_pairs.fetch_add(1, std::memory_order_relaxed);
  constexpr uint32_t kFixed = 5;  // the motion type (+232)
  if (REX_LOAD_U8(a + 232) != kFixed && REX_LOAD_U8(b + 232) != kFixed && REX_LOAD_U32(a + 200) != REX_LOAD_U32(b + 200)) {
    ctx.r3.u64 = REX_LOAD_U32(a + 8);
    ctx.r4.u64 = a;
    ctx.r5.u64 = b;
    __imp__sub_82492238(ctx, base);
  }
}

REX_EXTERN(__imp__sub_82D258D8);
REX_HOOK_RAW(sub_82D258D8) {
  Window *const w = t_window;
  const uint32_t object = ctx.r3.u32;
  if (w && w->object)
    Finish(*w, ctx, base);
  if (!w || w->over) {
    __imp__sub_82D258D8(ctx, base);
    return;
  }
  w->object = object;
  w->next = 0;
  if (AddOn())
    Note(*w, ctx, base, __imp__sub_82D258D8);
  else
    __imp__sub_82D258D8(ctx, base);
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

MGR_SET_HOOK(sub_82D251A0, kA)
MGR_SET_HOOK(sub_82D254D0, kB)
MGR_SET_HOOK(sub_82D252B0, kC)
MGR_SET_HOOK(sub_82D24E38, kD)
MGR_VIRTUAL_HOOK(sub_82D20B08)
MGR_VIRTUAL_HOOK(sub_82D207A8)
MGR_SETUP_HOOK(sub_82B07830, 0)
MGR_SETUP_HOOK(sub_82B49970, 1)
MGR_SETUP_HOOK(sub_82B5A380, 2)
MGR_SETUP_HOOK(sub_82B5AA28, 3)
MGR_SETUP_HOOK(sub_82B8F780, 4)
MGR_SETUP_HOOK(sub_83097328, 5)
MGR_SETUP_HOOK(sub_830ACA10, 6)
MGR_SETUP_HOOK(sub_830B49D8, 7)
MGR_SETUP_HOOK(sub_830EBBA0, 8)
MGR_SETUP_HOOK(sub_83103168, 9)
MGR_SETUP_HOOK(sub_8310DE98, 10)
MGR_SETUP_HOOK(sub_83127FD8, 11)
MGR_SETUP_HOOK(sub_831284B0, 12)
MGR_SETUP_HOOK(sub_8313EB50, 13)
MGR_SETUP_HOOK(sub_83143088, 14)
MGR_SETUP_HOOK(sub_831747C8, 15)
MGR_SETUP_HOOK(sub_831BDDF8, 16)
MGR_SETUP_HOOK(sub_831D22B8, 17)
MGR_SETUP_HOOK(sub_831E38A0, 18)
MGR_SETUP_HOOK(sub_83229750, 19)
MGR_SETUP_HOOK(sub_8322D390, 20)
MGR_SETUP_HOOK(sub_83235C08, 21)
MGR_SETUP_HOOK(sub_8326BB40, 22)
MGR_SETUP_HOOK(sub_8326C730, 23)
MGR_SETUP_HOOK(sub_82DB7D60, 24)
MGR_SETUP_HOOK(sub_82DC8900, 25)
MGR_SETUP_HOOK(sub_82DD6058, 26)
MGR_SETUP_HOOK(sub_82DEB558, 27)
MGR_SETUP_HOOK(sub_82E00E00, 28)
MGR_SETUP_HOOK(sub_82E27630, 29)
MGR_SETUP_HOOK(sub_82E44FD0, 30)
MGR_SETUP_HOOK(sub_82E62EB0, 31)
MGR_SETUP_HOOK(sub_82EA3A30, 32)
MGR_SETUP_HOOK(sub_82EB0D88, 33)
MGR_SETUP_HOOK(sub_82EB1430, 34)
MGR_SETUP_HOOK(sub_82EE5A30, 35)
MGR_SETUP_HOOK(sub_82F25528, 36)
MGR_SETUP_HOOK(sub_82F34C40, 37)
MGR_SETUP_HOOK(sub_82F49858, 38)
MGR_SETUP_HOOK(sub_82F52450, 39)
MGR_SETUP_HOOK(sub_82F7F720, 40)
MGR_SETUP_HOOK(sub_82FC4BF0, 41)
MGR_SETUP_HOOK(sub_82FFB698, 42)
MGR_SETUP_HOOK(sub_83039CC0, 43)
MGR_SETUP_HOOK(sub_83052250, 44)
MGR_SETUP_HOOK(sub_830CDEB8, 45)

// Every 10 s, from mgr_cut_steps.cpp's report.
void MgrFilterOnceReport() {
  const uint32_t runs = g_runs.exchange(0), asked = g_asked.exchange(0), done = g_done.exchange(0),
                 broken = g_broken.exchange(0), pairs = g_pairs.exchange(0);
  if (runs || broken)
    REXLOG_INFO("[filter once] 10 s: {} runs, {} updates asked, {} done; {} runs not as expected; {} pairs not made at "
                "the adding",
                runs, asked, done, broken, pairs);
}
