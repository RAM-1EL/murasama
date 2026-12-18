// Switch 2 (2026-12-16, mgr_cut_steps): where the game's own share of a cut goes.
//
// sub_828FBF68 takes each model being cut and runs sub_82BF26B8, which does one of its 22 steps (the number is at +24 of
// the cut object). It stays on one thread (it writes the game's global data) and costs up to 2 ms a frame in a Blade Mode,
// 6 ms in the worst ones (tests BI and BJ). With the key on it runs as the copy below, with a clock around each step and
// around the functions under them; every 10 s the log gets each step's and each function's calls, time and longest call,
// and the frame that spent the most there. The functions' times contain those of the functions they call.
//
// Test BK: the last step is 3/4 of it, and the long frames are ONE call of sub_82BABC98 (a game object made for a
// piece) of 6-7 ms, spent in none of the functions timed here. So with the key on (s2.77) the log also gets each such
// call over kSlowMs: the object's type id and name (the game's own table), its time, and the cutting thread's stacks
// read every 0.25 ms while it lasts (pause, read, resume, as sdk/src/ui/switch_perf.cpp does).
#include "generated/default/sa2_init.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#if defined(__SWITCH__)
#include <switch.h>
extern "C" void _start(void);
#else
#include <chrono>
#endif

REXCVAR_DEFINE_BOOL(mgr_cut_steps, false, "MGR/Diagnostics",
                    "The log gets every 10 s what each step of a cut costs on the game's thread (sub_82BF26B8)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Test BM (2026-12-16): the longest frame left (33 ms) had 17 ms of cuts, seven models reaching the last step together:
// that step makes the game objects of all their pieces, ~1.2 ms each. The steps go two a frame (sub_828FBFE0 runs the
// pass twice), 20 with 21, so a model may wait before step 20 as it does between any two frames: once a frame has its
// objects, the other models at step 20 stay there until the next one. A model whose object is going away never waits
// (the game then cleans the cut up), and a long queue gets more objects a frame, so none waits more than ~6 frames.
REXCVAR_DEFINE_INT32(mgr_cut_spread, 4, "MGR",
                     "Blade Mode: about how many game objects the cut models' last step makes in one frame, the other "
                     "models waiting for the next frames. 0 = all at once, as the game does")
    .range(0, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_828FBF68);
REX_EXTERN(__imp__sub_828FAC50);
REX_EXTERN(__imp__sub_82BF26B8);

namespace {

#if defined(__SWITCH__)
uint64_t Now() { return armGetSystemTick(); }
double Ms(uint64_t ticks) { static const double f = 1000.0 / double(armGetSystemTickFreq()); return double(ticks) * f; }
#else
uint64_t Now() { return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()); }
double Ms(uint64_t ticks) { return double(ticks) / 1e6; }
#endif

bool On() {
  static const bool on = REXCVAR_GET(mgr_cut_steps);
  return on;
}

int Spread() {
  static const int objects = REXCVAR_GET(mgr_cut_spread);
  return objects;
}
std::atomic<int> g_made{0};          // objects let through in this frame
std::atomic<int> g_waiting{0};       // objects held in this frame's passes
std::atomic<int> g_waited_last{0};   // and in the frame before
std::atomic<uint32_t> g_held{0};     // models held, for the log

// Whether the model at step 20 waits for the next frame.
bool Wait(uint8_t *base, uint32_t object, uint32_t cut) {
  const uint32_t owner = REX_LOAD_U32(object + 1248);
  if (REX_LOAD_U32(0x836D0000u + 10324) != 0xFFFFFFFFu || !owner || (REX_LOAD_U32(owner + 40) & 3))
    return false;  // sub_82BF26B8's own test: the cut is to be cleaned up
  const int pieces = int(REX_LOAD_U32(cut + 180));
  const int objects = pieces > 0 ? 2 * pieces : 1;
  const int limit = std::max(Spread(), g_waited_last.load(std::memory_order_relaxed) / 6);
  const int made = g_made.load(std::memory_order_relaxed);
  if (!made || made + objects <= limit) {
    g_made.store(made + objects, std::memory_order_relaxed);
    return false;
  }
  g_waiting.fetch_add(objects, std::memory_order_relaxed);
  g_held.fetch_add(1, std::memory_order_relaxed);
  return true;
}

constexpr int kSteps = 22, kFunctions = 17;
constexpr const char *kNames[kFunctions] = {"82BF14B8", "82BF1008", "82BF0C48", "82BF0140", "82BF2100", "82BF1D90",
                                            "82BEF938", "82BAC1B8", "82BABC98", "82C113F8", "82C10F30", "82D0E6E0",
                                            "82D0D980", "82C0E870", "82CC14B0", "82CC7FA0", "82B98828"};

struct Cost {
  uint32_t calls = 0;
  uint64_t time = 0, most = 0;
  void Add(uint64_t t) { ++calls; time += t; most = t > most ? t : most; }
  void Add(const Cost &o) { calls += o.calls; time += o.time; most = o.most > most ? o.most : most; }
};
struct Costs {
  uint64_t all = 0;
  Cost steps[kSteps + 1], functions[kFunctions];  // the last step: any other number
};

std::mutex g_mutex;  // the cutting thread's merge, once a call of sub_828FBF68, and the Swap's report
Costs g_frame, g_sum, g_worst;
uint32_t g_cut_frames = 0;
thread_local Costs *t_costs = nullptr;  // set while this thread is in a step

template <typename F>
void Timed(int function, F &&run) {
  Costs *costs = t_costs;
  if (!costs) {
    run();
    return;
  }
  const uint64_t start = Now();
  run();
  costs->functions[function].Add(Now() - start);
}

std::string Text(const Costs &c) {
  std::string s;
  for (int i = 0; i <= kSteps; ++i)
    if (c.steps[i].calls)
      s += fmt::format(" {}: {} x {:.2f} ms (most {:.2f});", i, c.steps[i].calls, Ms(c.steps[i].time), Ms(c.steps[i].most));
  s += " functions:";
  for (int i = 0; i < kFunctions; ++i)
    if (c.functions[i].calls)
      s += fmt::format(" {} {} x {:.2f} ms (most {:.2f});", kNames[i], c.functions[i].calls, Ms(c.functions[i].time),
                       Ms(c.functions[i].most));
  return s;
}

void Advance(PPCContext &ctx, uint8_t *base) {
  Costs costs;
  const uint64_t begin = Now();
  const uint32_t stack = ctx.r1.u32;
  ctx.r1.u32 = stack - 96;
  REX_STORE_U32(ctx.r1.u32, stack);
  constexpr uint32_t kCutter = 0x839349A0;  // lis -31853, addi 18848
  for (;;) {
    ctx.r3.u64 = kCutter + 240;
    __imp__sub_828FAC50(ctx, base);
    const uint32_t entry = ctx.r3.u32;
    if (!entry)
      break;
    ctx.r6.u64 = entry;
    const uint32_t object = REX_LOAD_U32(entry + 240);
    ctx.r5.u64 = object;
    if (!object)
      continue;
    const uint32_t cut = REX_LOAD_U32(object + 864);
    ctx.r3.u64 = cut;
    if (!cut)
      continue;
    ctx.r4.u64 = kCutter + 320;
    const uint32_t step = REX_LOAD_U32(cut + 24);
    if (step == 20 && Spread() && Wait(base, object, cut))
      continue;
    const uint64_t start = Now();
    t_costs = On() ? &costs : nullptr;
    __imp__sub_82BF26B8(ctx, base);
    t_costs = nullptr;
    costs.steps[step < kSteps ? step : kSteps].Add(Now() - start);
  }
  ctx.r1.u32 = stack;
  if (!On())
    return;
  costs.all = Now() - begin;
  std::lock_guard lock(g_mutex);
  g_frame.all += costs.all;
  for (int i = 0; i <= kSteps; ++i) g_frame.steps[i].Add(costs.steps[i]);
  for (int i = 0; i < kFunctions; ++i) g_frame.functions[i].Add(costs.functions[i]);
}

// ---- The slow objects (sub_82BABC98) ----
constexpr double kSlowMs = 1.5;
struct SlowObject {
  uint32_t type = 0, id = 0;
  double ms = 0.0;
};
constexpr int kMaxSlow = 16;
SlowObject g_slow[kMaxSlow];  // under g_mutex, as all below
int g_slow_count = 0;
uint8_t *g_guest = nullptr;  // the guest memory, set with the first slow object
std::atomic<uint64_t> g_create_start{0};  // tick of the call under way, 0 = none
std::atomic<uint32_t> g_create_thread{0};

#if defined(__SWITCH2__)
constexpr int kFrames = 24, kMaxStacks = 160;
struct Stack {
  uint32_t type = 0, at_us = 0;
  uint64_t pc = 0, lr = 0, frames[kFrames] = {};
};
Stack g_stacks[kMaxStacks];
int g_stack_count = 0;
std::atomic<uint32_t> g_create_type{0};

void Watch(void *) {
  for (;;) {
    svcSleepThread(250000);
    const uint64_t start = g_create_start.load(std::memory_order_acquire);
    if (!start || Ms(Now() - start) < kSlowMs)
      continue;
    const Handle thread = g_create_thread.load(std::memory_order_relaxed);
    Stack s;
    s.type = g_create_type.load(std::memory_order_relaxed);
    // Nothing between the pause and the resume may take a lock: the paused thread could hold it.
    if (R_FAILED(svcSetThreadActivity(thread, ThreadActivity_Paused)))
      continue;
    ThreadContext context;
    const bool read = g_create_start.load(std::memory_order_acquire) == start &&
                      R_SUCCEEDED(svcGetThreadContext3(&context, thread));
    if (read) {
      s.at_us = uint32_t(Ms(Now() - start) * 1000.0);
      s.pc = context.pc.x;
      s.lr = context.lr;
      MemoryInfo info;
      u32 page = 0;
      if (R_SUCCEEDED(svcQueryMemory(&info, &page, context.sp)) && (info.perm & Perm_R)) {
        const uint64_t low = info.addr, high = info.addr + info.size;
        uint64_t frame = context.fp;
        for (int i = 0; i < kFrames && frame >= low && frame + 16 <= high && !(frame & 7); ++i) {
          const uint64_t *link = reinterpret_cast<const uint64_t *>(frame);
          s.frames[i] = link[1];
          if (link[0] <= frame)
            break;
          frame = link[0];
        }
      }
    }
    svcSetThreadActivity(thread, ThreadActivity_Runnable);
    if (!read)
      continue;
    std::lock_guard lock(g_mutex);
    if (g_stack_count < kMaxStacks)
      g_stacks[g_stack_count++] = s;
  }
}

void StartWatch() {
  static const bool started = [] {
    static Thread thread;
    return R_SUCCEEDED(threadCreate(&thread, Watch, nullptr, nullptr, 0x8000, 0x2A, -2)) &&
           R_SUCCEEDED(threadStart(&thread));
  }();
  (void)started;
}
#endif

void Create(PPCContext &ctx, uint8_t *base, int function, void (*original)(PPCContext &, uint8_t *)) {
  if (!t_costs || g_create_start.load(std::memory_order_relaxed)) {  // not a cut's, or one inside another
    Timed(function, [&] { original(ctx, base); });
    return;
  }
  const uint32_t what = REX_LOAD_U32(ctx.r4.u32 + 12);
  const uint32_t id = REX_LOAD_U32(what + 4), type = REX_LOAD_U32(what + 8);
#if defined(__SWITCH2__)
  StartWatch();
  g_create_thread.store(threadGetCurHandle(), std::memory_order_relaxed);
  g_create_type.store(type, std::memory_order_relaxed);
#endif
  const uint64_t start = Now();
  g_create_start.store(start, std::memory_order_release);
  Timed(function, [&] { original(ctx, base); });
  g_create_start.store(0, std::memory_order_release);
  const double ms = Ms(Now() - start);
  if (ms < kSlowMs)
    return;
  std::lock_guard lock(g_mutex);
  g_guest = base;
  if (g_slow_count < kMaxSlow)
    g_slow[g_slow_count] = {type, id, ms};
  ++g_slow_count;
}

// The name of a type in the game's factory table (id, factory, kind, name; mgr_object_census.cpp).
std::string TypeName(uint8_t *base, uint32_t type) {
  for (uint32_t e = 0x835193C8u; e < 0x835193C8u + 9344u; e += 16) {
    if (REX_LOAD_U32(e) != type)
      continue;
    std::string name;
    for (uint32_t a = REX_LOAD_U32(e + 12); name.size() < 48; ++a) {
      const char c = char(REX_LOAD_U8(a));
      if (!c)
        break;
      name += c;
    }
    return name;
  }
  return "?";
}

void ReportSlow(uint8_t *base) {  // g_mutex held
  if (g_slow_count) {
    std::string s;
    for (int i = 0; i < g_slow_count && i < kMaxSlow; ++i)
      s += fmt::format(" {:X} {} (id {:X}) {:.2f} ms;", g_slow[i].type, TypeName(base, g_slow[i].type), g_slow[i].id,
                       g_slow[i].ms);
    REXLOG_INFO("[cut steps] objects over {} ms: {};{}", kSlowMs, g_slow_count, s);
    g_slow_count = 0;
  }
#if defined(__SWITCH2__)
  const uint64_t image = reinterpret_cast<uint64_t>(&_start);
  for (int i = 0; i < g_stack_count;) {
    std::string s;
    for (int k = 0; k < 8 && i < g_stack_count; ++k, ++i) {
      const Stack &stack = g_stacks[i];
      s += fmt::format(" | {:X} at {} us: {:x} {:x} :", stack.type, stack.at_us, stack.pc - image, stack.lr - image);
      for (int f = 0; f < kFrames && stack.frames[f]; ++f)
        s += fmt::format(" {:x}", stack.frames[f] - image);
    }
    REXLOG_INFO("[cut stacks]{}", s);
  }
  g_stack_count = 0;
#endif
}

}  // namespace

REX_HOOK_RAW(sub_828FBF68) {
  if (On() || Spread())
    Advance(ctx, base);
  else
    __imp__sub_828FBF68(ctx, base);
}

#define MGR_STEP_HOOK(fn, index)   \
  REX_EXTERN(__imp__##fn);         \
  REX_HOOK_RAW(fn) { Timed(index, [&] { __imp__##fn(ctx, base); }); }

MGR_STEP_HOOK(sub_82BF14B8, 0)
MGR_STEP_HOOK(sub_82BF1008, 1)
MGR_STEP_HOOK(sub_82BF0C48, 2)
MGR_STEP_HOOK(sub_82BF0140, 3)
MGR_STEP_HOOK(sub_82BF2100, 4)
MGR_STEP_HOOK(sub_82BF1D90, 5)
MGR_STEP_HOOK(sub_82BEF938, 6)
MGR_STEP_HOOK(sub_82BAC1B8, 7)
REX_EXTERN(__imp__sub_82BABC98);
REX_HOOK_RAW(sub_82BABC98) { Create(ctx, base, 8, __imp__sub_82BABC98); }
MGR_STEP_HOOK(sub_82C113F8, 9)
MGR_STEP_HOOK(sub_82C10F30, 10)
MGR_STEP_HOOK(sub_82D0E6E0, 11)
MGR_STEP_HOOK(sub_82D0D980, 12)
MGR_STEP_HOOK(sub_82C0E870, 13)
MGR_STEP_HOOK(sub_82CC14B0, 14)
MGR_STEP_HOOK(sub_82CC7FA0, 15)
MGR_STEP_HOOK(sub_82B98828, 16)

void MgrFilterOnceReport();  // mgr_filter_once.cpp

// At each of the game's Swaps (mgr_job_report.cpp, MgrJobReportFrame).
void MgrCutStepsFrame(double frame_ms) {
  g_made.store(0, std::memory_order_relaxed);
  g_waited_last.store(g_waiting.exchange(0, std::memory_order_relaxed), std::memory_order_relaxed);
  if (!On())
    return;
  static uint64_t reported = Now();
  static double worst_ms = 0.0;
  std::lock_guard lock(g_mutex);
  if (g_frame.all) {
    ++g_cut_frames;
    g_sum.all += g_frame.all;
    for (int i = 0; i <= kSteps; ++i) g_sum.steps[i].Add(g_frame.steps[i]);
    for (int i = 0; i < kFunctions; ++i) g_sum.functions[i].Add(g_frame.functions[i]);
    if (g_frame.all > g_worst.all) {
      g_worst = g_frame;
      worst_ms = frame_ms;
    }
    g_frame = Costs{};
  }
  if (Ms(Now() - reported) < 10000.0)
    return;
  reported = Now();
  MgrFilterOnceReport();
  if (const uint32_t held = g_held.exchange(0))
    REXLOG_INFO("[cut spread] 10 s: {} waits of a model for the next frame's pass", held);
  if (g_cut_frames) {
    REXLOG_INFO("[cut steps] 10 s, {} frames with a cut, {:.2f} ms in all;{}", g_cut_frames, Ms(g_sum.all), Text(g_sum));
    REXLOG_INFO("[cut steps] the worst: {:.2f} ms in a frame of {:.2f} ms;{}", Ms(g_worst.all), worst_ms, Text(g_worst));
  }
  ReportSlow(g_guest);
  g_sum = g_worst = Costs{};
  g_cut_frames = 0;
}
