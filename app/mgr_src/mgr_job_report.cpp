// Switch 2 (2026-12-16, mgr_job_report): which of the game's jobs its frames wait for.
//
// The game splits a frame's work in jobs by one mechanism: sub_828DC490(group, n) releases n - 1 workers, runs the job
// itself as number 0 and waits for each of theirs; a worker (sub_828DCF28) waits, runs the job and signals. Group: +0 the
// slots (24 bytes each: +0 the group, +8 start, +12 done, +16 function, +20 argument), +4 how many, +8 flags (2: leave),
// +12 n, +16 busy. With the key on, both run as the copies below, the same steps with a clock around them; off, the
// originals run. Every 10 s the log gets, a frame, for the usual and the long frames apart, each job function's
// wall time, the leader's own share and its wait, and the workers' start delay and run time (and their CPU time: the
// rest of the run is locks, or another thread on the core), and what the leader did alone before it.
#include "generated/default/sa2_init.h"

#include <algorithm>
#include <atomic>
#include "mgr_bs.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#if defined(__SWITCH__)
extern "C" {
#include <switch/arm/counter.h>
#include <switch/kernel/svc.h>
}
#else
#include <chrono>
#endif

REXCVAR_DEFINE_BOOL(mgr_job_report, false, "MGR/Diagnostics",
                    "The log gets every 10 s what each of the game's job functions costs a frame, the long frames "
                    "(mgr_job_report_ms) apart")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(mgr_job_report_ms, 18, "MGR/Diagnostics", "mgr_job_report: a frame this long or longer is a long one")
    .range(1, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// The game cuts a model in steps (sub_8291B8C0 moves each model to its next one), and a step's pieces go in a lock-free
// queue that sub_8291B740 empties. The queue takes several threads, and sub_8291A370 gives every worker the function, but
// then it asks for one thread only: in a Blade Mode's longest frames the leader cuts alone for up to 4.7 ms (test BI);
// split, the same work takes 2 to 3 times less (test BJ).
// Read before splitting it: a piece's steps write only its own data, their scratch memory is one arena a worker (other
// split jobs use the same ones), the heap they share has its lock, and no step adds to the queue.
REXCVAR_DEFINE_BOOL(mgr_cut_split, true, "MGR/Performance",
                    "Blade Mode: the pieces of a cut are worked on by all the game's job threads instead of one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(mgr_world_ab, false, "MGR/Diagnostics",
                    "BQ: alternate normal and 32 us bounded active waits for physics world access")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(mgr_cpu_probe, false, "MGR/Diagnostics",
                    "BO: frame times, Havok world acquisitions in 82D2EEC0 and virtual calls in 82BBFCE8")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REX_EXTERN(__imp__sub_82BBE880);
REX_EXTERN(__imp__sub_828DC490);
REX_EXTERN(__imp__sub_828DCF28);
REX_EXTERN(__imp__sub_828DD038);
REX_EXTERN(__imp__sub_82323870);
REX_EXTERN(__imp__sub_823239A8);
REX_EXTERN(__imp__sub_828DCCE8);

#if defined(__SWITCH2__)
namespace mgr_bs { static bool Enabled(); }
#endif
namespace {

#if defined(__SWITCH__)
uint64_t Now() { return armGetSystemTick(); }
double Ms(uint64_t ticks) { static const double f = 1000.0 / double(armGetSystemTickFreq()); return double(ticks) * f; }
// This thread's CPU time, the same ticks.
uint64_t Cpu() {
  u64 ticks = 0;
  if (svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX) != 0) return 0;
  return ticks;
}
#else
uint64_t Now() { return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()); }
double Ms(uint64_t ticks) { return double(ticks) / 1e6; }
uint64_t Cpu() { return Now(); }
#endif

#include "mgr_bo.inc"

bool On() {
  static const bool on = REXCVAR_GET(mgr_job_report);
#if defined(__SWITCH2__)
  if (mgr_bs::Enabled()) return true;
#endif
  return on || BoOn();
}

// A worker's last run, by its slot's guest address. Written before it signals, read by the leader after it waited.
struct Run {
  Probe probe;
  std::atomic<uint32_t> slot{0};
  std::atomic<uint64_t> start{0}, end{0}, cpu{0};
};
Run g_runs[256];
Run *RunOf(uint32_t slot) {
  for (uint32_t i = (slot / 24) % 256, n = 0; n < 256; i = (i + 1) % 256, ++n) {
    uint32_t have = g_runs[i].slot.load(std::memory_order_acquire);
    if (have == slot) return &g_runs[i];
    if (!have && (g_runs[i].slot.compare_exchange_strong(have, slot) || have == slot)) return &g_runs[i];
  }
  return nullptr;
}

// mgr_cut_split: the threads for this fork. The queue's length is at +48 of the job's argument.
constexpr uint32_t kCutPieces = 0x8291B740;
std::atomic<uint32_t> g_cut_forks{0}, g_cut_pieces{0}, g_cut_most{0};
void SplitCut(PPCContext &ctx, uint8_t *base) {
  if (ctx.r4.s32 != 1)
    return;
  const uint32_t group = ctx.r3.u32, slot = REX_LOAD_U32(group);
  if (!slot || REX_LOAD_U32(slot + 16) != kCutPieces)
    return;
  const int32_t pieces = int32_t(REX_LOAD_U32(REX_LOAD_U32(slot + 20) + 48));
  if (On()) {
    g_cut_forks.fetch_add(1, std::memory_order_relaxed);
    g_cut_pieces.fetch_add(uint32_t(std::max(pieces, 0)), std::memory_order_relaxed);
    if (pieces > int32_t(g_cut_most.load(std::memory_order_relaxed)))
      g_cut_most.store(uint32_t(pieces), std::memory_order_relaxed);
  }
  static const bool split = REXCVAR_GET(mgr_cut_split);
  if (split && pieces > 1)
    ctx.r4.s64 = std::min<int32_t>(pieces, int32_t(REX_LOAD_U32(group + 4)));
}

struct Job {
  Probe probe;
  uint32_t function = 0, forks = 0, jobs = 0;
  // Summed over the forks: the whole, the leader's own share, its wait; the slowest worker's start delay and run; all
  // the workers' runs and their CPU time; what the leader did alone since its last fork or yield.
  uint64_t wall = 0, own = 0, wait = 0, late = 0, slowest = 0, run = 0, cpu = 0, alone = 0, alone_cpu = 0;
  void Add(const Job &o) {
    probe.Merge(o.probe);
    forks += o.forks; jobs += o.jobs; wall += o.wall; own += o.own; wait += o.wait; late += o.late;
    slowest += o.slowest; run += o.run; cpu += o.cpu; alone += o.alone; alone_cpu += o.alone_cpu;
  }
};
struct Frames {
  uint32_t count = 0;
  double ms = 0.0;
  uint64_t yield = 0;
  std::vector<Job> jobs;
};
std::mutex g_mutex;           // the leader's side and the report: a few hundred short holds a frame
std::vector<Job> g_frame;     // the open frame
uint64_t g_frame_yield = 0;
Frames g_frames[2];           // usual, long
thread_local uint64_t t_alone = 0, t_alone_cpu = 0;
thread_local uint32_t t_forks = 0;  // since this thread's last turn: many of them, it leads the frame

void AddTo(std::vector<Job> &jobs, const Job &job) {
  for (Job &j : jobs) {
    if (j.function == job.function) {
      j.Add(job);
      return;
    }
  }
  jobs.push_back(job);
}

void Fork(PPCContext &ctx, uint8_t *base) {
  const uint32_t group = ctx.r3.u32;
  const int32_t n = std::min<int32_t>(ctx.r4.s32, int32_t(REX_LOAD_U32(group + 4)));
  // Busy: the original returns without running anything.
  auto *busy = reinterpret_cast<uint32_t *>(REX_RAW_ADDR(group + 16));
  uint32_t free = 0;
  if (!__atomic_compare_exchange_n(busy, &free, __builtin_bswap32(1), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return;
  const uint32_t stack = ctx.r1.u32;
  ctx.r1.u32 = stack - 144;
  REX_STORE_U32(ctx.r1.u32, stack);

  const uint64_t begin = Now(), begin_cpu = Cpu();
  Job job;
  job.function = REX_LOAD_U32(REX_LOAD_U32(group) + 16);
  job.forks = 1;
  job.jobs = uint32_t(std::max(n, 1));
  if (t_alone) {
    job.alone = begin - t_alone;
    job.alone_cpu = mgr_bs::CpuDelta(t_alone_cpu, begin_cpu);
  }
  REX_STORE_U32(group + 12, uint32_t(n));
  for (int32_t i = 1; i < int32_t(REX_LOAD_U32(group + 12)); ++i) {
    ctx.r3.u64 = REX_LOAD_U32(REX_LOAD_U32(group) + uint32_t(i) * 24 + 8);
    ctx.r4.s64 = 1;
    ctx.r5.s64 = 0;
    __imp__sub_82323870(ctx, base);
  }
  const uint32_t first = REX_LOAD_U32(group);
  const uint64_t own = Now();
  t_alone = 0;  // a fork inside the job counts no time alone
  ctx.r3.s64 = 0;
  ctx.r4.u64 = REX_LOAD_U32(first + 20);
  Dispatch(ctx, base, job.function, job.probe);
  const uint64_t wait = Now();
  for (int32_t i = 1; i < int32_t(REX_LOAD_U32(group + 12)); ++i) {
    const uint32_t slot = REX_LOAD_U32(group) + uint32_t(i) * 24;
    ctx.r3.u64 = REX_LOAD_U32(slot + 12);
    ctx.r4.s64 = -1;
    __imp__sub_823239A8(ctx, base);
    if (const Run *run = RunOf(slot)) {
      const uint64_t start = run->start.load(std::memory_order_relaxed), end = run->end.load(std::memory_order_acquire);
      if (start >= begin && end >= start) {
        job.probe.Merge(run->probe);
        job.run += end - start;
        job.cpu += run->cpu.load(std::memory_order_relaxed);
        if (end - start > job.slowest) {
          job.slowest = end - start;
          job.late = start - begin;
        }
      }
    }
  }
  const uint64_t done = Now();
  REX_STORE_U32(group + 12, 0);
  __atomic_store_n(busy, 0, __ATOMIC_SEQ_CST);
  ctx.r1.u32 = stack;

  job.wall = done - begin;
  job.own = wait - own;
  job.wait = done - wait;
  {
    std::lock_guard lock(g_mutex);
    AddTo(g_frame, job);
  }
  ++t_forks;
  t_alone = Now();
  t_alone_cpu = Cpu();
}

void Worker(PPCContext &ctx, uint8_t *base) {
  const uint32_t slot = ctx.r3.u32;
  const uint32_t stack = ctx.r1.u32;
  ctx.r1.u32 = stack - 128;
  REX_STORE_U32(ctx.r1.u32, stack);
  const uint32_t group = REX_LOAD_U32(slot);
  int64_t kept = -1;
  if (const uint32_t init = REX_LOAD_U32(group + 68)) {
    REX_CALL_INDIRECT_FUNC(init);
    kept = ctx.r3.s64;
  }
  Run *run = RunOf(slot);
  for (;;) {
    ctx.r3.u64 = REX_LOAD_U32(slot + 8);
    ctx.r4.s64 = -1;
    __imp__sub_823239A8(ctx, base);
    if (REX_LOAD_U32(group + 8) & 2)
      break;
    const uint64_t start = Now(), cpu = Cpu();
    ctx.r3.s64 = 0;
    ctx.r4.u64 = REX_LOAD_U32(slot + 20);
    Probe probe;
    Dispatch(ctx, base, REX_LOAD_U32(slot + 16), probe);
    if (run) run->probe = probe;
    t_alone = 0;  // it led forks inside its job: the wait for the next job is not time alone
    if (run) {
      run->cpu.store(mgr_bs::CpuDelta(cpu, Cpu()), std::memory_order_relaxed);
      run->start.store(start, std::memory_order_relaxed);
      run->end.store(Now(), std::memory_order_release);
    }
    ctx.r3.u64 = REX_LOAD_U32(slot + 12);
    ctx.r4.s64 = 1;
    ctx.r5.s64 = 0;
    __imp__sub_82323870(ctx, base);
  }
  if (const uint32_t leave = REX_LOAD_U32(group + 72)) {
    ctx.r3.s64 = kept;
    REX_CALL_INDIRECT_FUNC(leave);
  }
  __imp__sub_828DCCE8(ctx, base);
  ctx.r1.u32 = stack;
}

// The interval includes pacing, work excludes it. Sample at the same
// NoteRelease boundary as the per-job data. Keep only the slowest eight
// examples per 10 s to avoid synchronous file output on every late frame.
struct BoFrame {
  uint64_t id = 0;
  double interval = 0, work = 0;
  Job physics, objects;
};
void BoTick(double work, bool flush) {
  static uint64_t last = 0, id = 0;
  static BoFrame worst[8];
  static uint32_t count = 0, slow = 0, skipped = 0;
  const uint64_t now = Now();
  const double interval = last ? Ms(now - last) : 0;
  last = now;
  ++id;
  if (interval > 0 && interval < 100 && work < 100) {
    ++count;
    if (interval > 20 || work > 20) {
      ++slow;
      auto &low = *std::min_element(worst, worst + 8, [](const auto &a, const auto &b) {
        return a.interval < b.interval;
      });
      if (interval > low.interval) {
        low = BoFrame{id, interval, work, {}, {}};
        for (const Job &j : g_frame) {
          if (j.function == kPhysics) low.physics = j;
          if (j.function == kObjects) low.objects = j;
        }
      }
    }
  } else ++skipped;
  if (!flush) return;
  REXLOG_INFO("[BO] {} intervals, {} over 20 ms (work or interval), {} skipped (first or >=100 ms)", count, slow, skipped);
  for (auto &f : worst) {
    if (!f.id) continue;
    const Probe &h = f.physics.probe, &o = f.objects.probe;
    REXLOG_INFO("[BO] #{} interval {:.2f} work {:.2f} ms; physics {:.2f} leader wait {:.2f}, world {} acquire sum {:.3f} max {:.3f} hold sum {:.3f}; objects {:.2f} leader wait {:.2f}, {} calls sum {:.3f} max {:.3f} ms target {:08X} vtable {:08X}+{} obj {:08X}",
                f.id, f.interval, f.work, Ms(f.physics.wall), Ms(f.physics.wait), h.locks, Ms(h.acquire), Ms(h.peak),
                Ms(h.hold), Ms(f.objects.wall), Ms(f.objects.wait), o.calls, Ms(o.methods), Ms(o.longest),
                o.target, o.table, o.offset, o.object);
    f = {};
  }
  count = slow = skipped = 0;
}

#include "mgr_bq.inc"

void Report(const char *what, Frames &f) {
  if (!f.count)
    return;
  const double n = f.count;
  std::sort(f.jobs.begin(), f.jobs.end(),
            [](const Job &a, const Job &b) { return a.wall + a.alone > b.wall + b.alone; });
  Job all;
  for (const Job &j : f.jobs) all.Add(j);
  const auto ms = [n](uint64_t ticks) { return Ms(ticks) / n; };
  REXLOG_INFO("[jobs] {}: {} frames, {:.2f} ms a frame; a frame: forks {:.1f}, wall {:.2f} ms (leader's share {:.2f}, its wait "
              "{:.2f}), workers {:.2f} ms run, {:.2f} on a core; leader alone between them {:.2f} ms ({:.2f} on a core); "
              "waiting for its turn {:.2f} ms",
              what, f.count, f.ms / n, all.forks / n, ms(all.wall), ms(all.own), ms(all.wait), ms(all.run), ms(all.cpu),
              ms(all.alone), ms(all.alone_cpu), ms(f.yield));
  for (size_t i = 0; i < f.jobs.size() && i < 14; ++i) {
    const Job &j = f.jobs[i];
    REXLOG_INFO("[jobs]   {:08X}: {:.1f} forks of {:.1f}, wall {:.2f} (share {:.2f}, wait {:.2f}); the slowest worker started "
                "{:.2f} late, ran {:.2f}; workers {:.2f} run, {:.2f} on a core; alone before it {:.2f} ({:.2f} on a core)",
                j.function, j.forks / n, double(j.jobs) / std::max(1u, j.forks), ms(j.wall), ms(j.own), ms(j.wait),
                ms(j.late), ms(j.slowest), ms(j.run), ms(j.cpu), ms(j.alone), ms(j.alone_cpu));
  }
  if (BoOn()) {
    for (const Job &j : f.jobs) {
      const Probe &p = j.probe;
      if (j.function == kPhysics)
        REXLOG_INFO("[BO] {} physics/frame: {:.1f} world locks, acquire sum {:.3f} hold sum {:.3f} ms, worst single acquire {:.3f} ms",
                    what, p.locks / n, ms(p.acquire), ms(p.hold), Ms(p.peak));
      if (j.function == kObjects)
        REXLOG_INFO("[BO] {} objects/frame: {:.1f} calls, sum {:.3f} ms, worst single {:.3f} ms target {:08X} vtable {:08X}+{} obj {:08X}",
                    what, p.calls / n, ms(p.methods), Ms(p.longest), p.target, p.table, p.offset, p.object);
    }
  }
  f = Frames{};
}

}  // namespace
#if defined(__SWITCH2__)
#include "mgr_br.inc"
#include "mgr_bs.inc"
#endif

REX_HOOK_RAW(sub_828DC490) {
  SplitCut(ctx, base);
  if (On())
    Fork(ctx, base);
  else
    __imp__sub_828DC490(ctx, base);
}

REX_HOOK_RAW(sub_828DCF28) {
  if (On())
    Worker(ctx, base);
  else
    __imp__sub_828DCF28(ctx, base);
}

// A game task gives its turn back to the main thread and waits for the next one.
REX_HOOK_RAW(sub_828DD038) {
  if (!On()) {
    __imp__sub_828DD038(ctx, base);
    return;
  }
  const bool leader = t_alone && t_forks >= 8;
  const uint64_t start = Now();
  if (leader) {
    // What it did after its last fork: function 0.
    Job tail;
    tail.alone = start - t_alone;
    tail.alone_cpu = mgr_bs::CpuDelta(t_alone_cpu, Cpu());
    std::lock_guard lock(g_mutex);
    AddTo(g_frame, tail);
  }
  t_forks = 0;
  __imp__sub_828DD038(ctx, base);
  t_alone = 0;
  if (leader) {
    const uint64_t end = Now();
    t_alone_cpu = Cpu();
    t_alone = end;
    std::lock_guard lock(g_mutex);
    g_frame_yield += end - start;
  }
}

// At each of the game's Swaps (render_thread.cpp, OnGameSwapForHitches).
void MgrCutStepsFrame(double frame_ms);  // mgr_cut_steps.cpp

extern "C" void MgrJobReportFrame(double frame_ms) {
#if defined(__SWITCH2__)
  const bool deep = mgr_bs::Enabled();
  const auto arrival = deep ? Now() : 0;
  if (!deep) mgr_br::Frame(frame_ms);
#endif
  MgrCutStepsFrame(frame_ms);
  if (!On())
    return;
  static const double limit = double(REXCVAR_GET(mgr_job_report_ms));
  static uint64_t reported = Now();
  std::unique_lock lock(g_mutex);
#if defined(__SWITCH2__)
  mgr_bs::Row row{frame_ms};
  if (deep) {
    for (const Job& j : g_frame) {
      row.wait += Ms(j.wait);
      row.workerCpu += Ms(j.cpu);
      if (j.function == kPhysics) {
        row.physics = Ms(j.wall);
        row.lock = Ms(j.probe.acquire);
      }
      if (j.function == kObjects) {
        row.objects = Ms(j.wall);
        row.method = Ms(j.probe.longest);
        row.target = j.probe.target;
      }
    }
  }
#endif
  // Not the loadings.
  if (frame_ms < 100.0) {
    Frames &f = g_frames[frame_ms >= limit ? 1 : 0];
    ++f.count;
    f.ms += frame_ms;
    f.yield += g_frame_yield;
    for (const Job &j : g_frame) AddTo(f.jobs, j);
  }
  const bool flush = Ms(Now() - reported) >= 10000.0;
  if (BqOn()) BqTick(frame_ms, flush);
  if (BoOn()) BoTick(frame_ms, flush);
  g_frame.clear();
  g_frame_yield = 0;
#if defined(__SWITCH2__)
  if (deep) {
    lock.unlock();
    mgr_bs::Frame(row, arrival);
  }
#endif
  if (!flush)
    return;
  reported = Now();
  Report("usual", g_frames[0]);
  Report("long", g_frames[1]);
  if (const uint32_t forks = g_cut_forks.exchange(0))
    REXLOG_INFO("[jobs] cuts: {} steps in 10 s, {:.1f} pieces each, {} at most; {}", forks,
                double(g_cut_pieces.exchange(0)) / forks, g_cut_most.exchange(0),
                REXCVAR_GET(mgr_cut_split) ? "split" : "one thread");
}
