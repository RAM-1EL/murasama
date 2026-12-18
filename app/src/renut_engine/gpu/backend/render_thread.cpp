/**
 * @file    gpu/backend/render_thread.cpp
 */
#include "renut_engine/gpu/backend/render_thread.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <fmt/format.h>
#include <string>
#include <rex/frame_latency.h>
#include <rex/input/read_hook.h>  // sa2-nx (2026-10-20): late input on SA2's reads
#include <vector>
#if defined(__SWITCH__)
#include <switch.h>  // armGetSystemTick (mgr_spike_ms)
#endif

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"

#include <rex/cvar.h>

// sa2-nx (2026-10-20): see g_done_waiters and Run.
// Switch 2 (2026-12-14): how many frames the game thread may queue ahead of the render thread (Renut: 1). 2 lets the
// game prepare the next frame while the render thread and GPU finish this one, at a frame more of latency.
REXCVAR_DEFINE_INT32(renut_frames_ahead, int32_t(::renut::gpu::render_thread::kMaxFramesAhead), "Nuts&Bolts/Graphics",
                     "Frames the game may queue ahead of the render thread (1 = Renut's; 2 or 3 overlap more work at "
                     "a frame more of input latency each)")
    .range(1, 3)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Switch 2 (2026-12-16): see OnGameSwapForHitches.
REXCVAR_DEFINE_INT32(mgr_spike_ms, 0, "MGR/Diagnostics",
                     "A game frame (Swap to Swap) this long or longer gets a [hitch] line and, with "
                     "switch_profile_stacks, its samples in rex_profile.log's 'during the hitches' section. 0: 50 ms, "
                     "log line only")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(mgr_slow_frame_ms, 0, "MGR/Diagnostics",
                     "A frame the render thread ends this long or longer after the one before gets a [slow frame] line "
                     "with the time of each of its stages (0: off)")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sa2_renut_done_notify_waiters, true, "SA2/Renderer",
                    "Renut's render thread signals its work done (frames, fences, drains) only when a thread waits for "
                    "it: a signal is a kernel call on the Switch even with nobody waiting, and it made one after every "
                    "batch of work. Off: after every batch, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sa2_renut_prefetch_next, true, "SA2/Renderer",
                    "Renut's render thread asks for the next draw's capture (written on the game thread's core) to be "
                    "brought into its cache while it does the draw before it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sa2_renut_wake_batch, 16, "SA2/Renderer",
                     "Renut's render thread, when it has caught up and sleeps, is woken by the game's draws only once "
                     "this many are queued (each wake is a kernel call on both threads; the fourth console run woke it "
                     "for almost every draw). Every other item (frames, fences, resources), every wait for it and a "
                     "2 ms timer still wake it at once. 1 or less: every draw wakes it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Switch 2 (2026-12-15, test AF): the game's draws reached the queue one at a time, each through g_mutex, whose cache
// line the render thread takes too: mutexLock and mutexUnlock were 9 % of the draw thread in heavy Blade Mode.
REXCVAR_DEFINE_INT32(renut_draw_push_batch, 0, "Nuts&Bolts/Graphics",
                     "The game's draws wait in a list of their own (its lock stays on the game's core) and reach the "
                     "render thread's queue this many at a time; any other queued work, frame or wait hands them over "
                     "first, so the order is kept. 0 = one at a time (the original)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sa2_renut_batch_clock, true, "SA2/Renderer",
                    "Renut's render thread reads the clock once per batch of work instead of once per item (about "
                    "1,800 items a frame in City Escape); its busy time per frame is the same sum")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace renut::gpu::render_thread {

namespace {

using Clock = std::chrono::steady_clock;

struct Item {
  std::function<void()> work;
  bool locked = true;  // run with State().mutex held
  const void *prefetch[2] = {};  // sa2-nx (2026-10-20, sa2_renut_prefetch_next): fetched while the item before runs
};

// sa2-nx (2026-10-20, sa2_renut_prefetch_next): the next item's data into the cache (its first lines).
inline void PrefetchItem(const Item &item) {
  if (const auto *a = static_cast<const char *>(item.prefetch[0])) {
    __builtin_prefetch(a);
    __builtin_prefetch(a + 64);
  }
  if (const auto *b = static_cast<const char *>(item.prefetch[1])) {
    __builtin_prefetch(b);
    __builtin_prefetch(b + 64);
    __builtin_prefetch(b + 128);
    __builtin_prefetch(b + 192);
  }
}

std::mutex g_mutex;
std::condition_variable g_work_cv;  // work queued, or stopping
// banjo-nx (banjo_renut_queue_notify_idle): the render thread is in g_work_cv.wait (under g_mutex). A push notifies only
// then: on the Switch every notify is a kernel call, about 1,500 a frame from the game threads, most of them while the
// render thread is busy and not waiting. The render thread reads the queue under g_mutex before it sleeps, so a push
// it has not seen is never missed.
bool g_render_waiting = false;
std::condition_variable g_done_cv;  // work done: frames, fences, drains; or stopped
// sa2-nx (2026-10-20, sa2_renut_done_notify_waiters): threads in g_done_cv's waits (under g_mutex). A done signal goes
// only when there is one: a waiter checks its condition under g_mutex before it counts itself and sleeps, and the
// state it waits for changes under g_mutex too, so no signal it needs is skipped.
int g_done_waiters = 0;
bool DoneNotifyAll() {
  static const bool on = REXCVAR_GET(sa2_renut_done_notify_waiters);
  return !on;
}
// sa2-nx (2026-10-20, sa2_renut_wake_batch): the draws queued before a sleeping render thread is woken (1: each).
size_t WakeBatch() {
  static const size_t n = size_t(std::max(1, int(REXCVAR_GET(sa2_renut_wake_batch))));
  return n;
}
std::vector<Item> g_queue;
// renut_draw_push_batch: the draws not yet in g_queue, in order. Lock order: g_pending_mutex, then g_mutex.
std::mutex g_pending_mutex;
std::vector<Item> g_pending;
size_t PushBatch() {
  static const size_t n = size_t(std::max(0, int(REXCVAR_GET(renut_draw_push_batch))));
  return n;
}
std::once_flag g_start_once;
std::thread::id g_thread_id;
bool g_running = false;   // the thread takes work
bool g_stopping = false;  // Stop: finish what is queued, then end
uint64_t g_items_queued = 0;
uint64_t g_items_done = 0;
uint64_t g_frames_queued = 0;
uint64_t g_frames_done = 0;
uint64_t g_fences_done = 0;  // fence completions written, plus callbacks reached
uint64_t g_callbacks_reached = 0;
uint64_t g_callbacks_run = 0;
// Fence completions waiting for their callbacks, in order.
struct PendingFence {
  u32 completion_va;
  u32 fence;
  uint64_t after_callback;
};
std::vector<PendingFence> g_pending_fences;

// Requires g_mutex.
void WriteFence(u32 completion_va, u32 fence) {
  if (auto *word = GuestPtr<be_u32>(completion_va))
    *word = fence;
  ++g_fences_done;
}

// Render thread only: time spent running work since the last frame ended, and
// when the running item started; of that time, how much it waited (WaitScope).
Clock::duration g_busy{};
Clock::time_point g_item_start{};
Clock::duration g_waited{};
thread_local bool t_render_thread = false;

void Execute(Item &item) {
  if (item.locked) {
    std::lock_guard lock(State().mutex);
    item.work();
  } else {
    item.work();
  }
}

void Run() {
  {
    // banjo-nx: the thread may be a plain pthread on the Switch (Start), so it records its own id.
    std::lock_guard lock(g_mutex);
    g_thread_id = std::this_thread::get_id();
  }
#if defined(_WIN32)
  SetThreadDescription(GetCurrentThread(), L"renut render");
#endif
  banjo::renut_gpu::OnRenderThreadStart();  // banjo-nx: its core and priority on the Switch
  t_render_thread = true;
  std::vector<Item> batch;
  for (;;) {
    {
      std::unique_lock lock(g_mutex);
      g_render_waiting = true;
      if (WakeBatch() > 1) {
        // sa2-nx (sa2_renut_wake_batch): draws queued without a wake are taken within 2 ms at the latest.
        while (g_queue.empty() && !g_stopping)
          g_work_cv.wait_for(lock, std::chrono::milliseconds(2));
      } else {
        g_work_cv.wait(lock, [] { return !g_queue.empty() || g_stopping; });
      }
      g_render_waiting = false;
      if (g_queue.empty())
        break;
      batch.swap(g_queue);
    }
    // banjo-nx (2026-10-19, render-thread proposal 19): one clock read per item (the end of one is the start of the
    // next). Its other half, one State().mutex hold across consecutive locked items, hung the emulator run at the
    // first loading screen (a game thread's hook waits on the lock while the render thread's next item waits on it):
    // each item takes the lock on its own, as before.
    Clock::time_point start = Clock::now();
    static const bool batch_clock = REXCVAR_GET(sa2_renut_batch_clock);
    if (batch_clock) {
      // sa2-nx (2026-10-20): the batch's start for every item (QueueFrame's item counts its frame up to itself from
      // there and leaves the rest of the batch to the next frame), one clock read at the end.
      g_item_start = start;
      static const bool prefetch = REXCVAR_GET(sa2_renut_prefetch_next);
      const size_t n = batch.size();
      for (size_t i = 0; i < n; ++i) {
        if (prefetch && i + 1 < n)
          PrefetchItem(batch[i + 1]);
        Execute(batch[i]);
      }
      g_busy += Clock::now() - start;
    } else {
      for (Item &item : batch) {
        g_item_start = start;
        Execute(item);
        const Clock::time_point end = Clock::now();
        g_busy += end - start;
        start = end;
      }
    }
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      g_items_done += batch.size();
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
    batch.clear();
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  g_done_cv.notify_all();
}

// Switch 2 (2026-12-16): Push calls this for every draw. The toolchain's std::call_once goes through pthread_once,
// which takes one process-wide lock at every call even once done (newlib: __libc_lock_acquire first): a global lock
// per draw, shared with every other call_once user. A flag read skips it once the thread is started.
std::atomic<bool> g_started{false};

void Start() {
  if (g_started.load(std::memory_order_acquire)) [[likely]]
    return;
  std::call_once(g_start_once, [] {
    InstallLateInput();  // banjo-nx (2026-10-19, banjo_late_input): the delay function (it reads the key per frame)
    std::lock_guard lock(g_mutex);
    g_running = true;
    // Never joined or destroyed: the renderer's objects are left at exit too
    // (Video::BeginShutdown), and a joinable std::thread destroyed at exit
    // would terminate the process.
    // banjo-nx: a 1 MB stack on the Switch (the conversions and the driver run deep on this thread), never joined
    // (banjo_renut_tuning.h); Run records its id.
    banjo::renut_gpu::StartLongLivedThread(Run, 1024 * 1024);
    RGPU_INFO("Render thread started");
  });
  g_started.store(true, std::memory_order_release);
}

// sa2-nx (2026-10-20, sa2_renut_wake_batch): before a thread waits for the render thread, the draws queued without a
// wake are handed over. Requires g_mutex.
void WakeForWaitLocked() {
  if (g_render_waiting && !g_queue.empty())
    g_work_cv.notify_one();
}

// renut_draw_push_batch: the waiting draws into g_queue. Requires g_pending_mutex and g_mutex; false when the thread
// takes no work any more (they are left in g_pending for the caller to run).
bool MovePendingLocked() {
  if (g_pending.empty())
    return true;
  if (!g_running || g_stopping)
    return false;
  for (Item &item : g_pending)
    g_queue.push_back(std::move(item));
  g_items_queued += g_pending.size();
  g_pending.clear();
  return true;
}

// renut_draw_push_batch: hands the waiting draws over (before a wait for the render thread). Takes both locks.
void FlushPendingDraws() {
  if (!PushBatch())
    return;
  std::vector<Item> orphans;
  {
    std::lock_guard pending(g_pending_mutex);
    if (g_pending.empty())
      return;
    std::unique_lock lock(g_mutex);
    if (!MovePendingLocked())
      orphans.swap(g_pending);
    const bool wake = g_render_waiting;
    lock.unlock();
    if (wake)
      g_work_cv.notify_one();
  }
  for (Item &item : orphans)
    Execute(item);
}

void Push(std::function<void()> work, bool locked, const void *prefetch0 = nullptr,
          const void *prefetch1 = nullptr, bool draw = false) {
  Start();
  const size_t push_batch = PushBatch();
  std::unique_lock<std::mutex> pending;
  if (push_batch) {
    pending = std::unique_lock<std::mutex>(g_pending_mutex);
    if (draw && g_pending.size() + 1 < push_batch) {
      g_pending.push_back({std::move(work), locked, {prefetch0, prefetch1}});
      return;
    }
  }
  {
    std::unique_lock lock(g_mutex);
    // (Work queued by the render thread's own work runs after it.)
    if (g_running && !g_stopping && MovePendingLocked()) {
      g_queue.push_back({std::move(work), locked, {prefetch0, prefetch1}});
      ++g_items_queued;
      // sa2-nx (sa2_renut_wake_batch): a draw wakes a sleeping render thread once enough are queued.
      const bool wake = (g_render_waiting && (!draw || g_queue.size() >= WakeBatch())) ||
                        !banjo::renut_gpu::QueueNotifyIdleOn();
      lock.unlock();
      if (pending.owns_lock())
        pending.unlock();
      if (wake)
        g_work_cv.notify_one();
      return;
    }
  }
  // Shutting down: nothing takes work any more, so run it here (the waiting draws first).
  std::vector<Item> orphans;
  orphans.swap(g_pending);
  if (pending.owns_lock())
    pending.unlock();
  for (Item &orphan : orphans)
    Execute(orphan);
  Item item{std::move(work), locked, {}};
  Execute(item);
}

} // namespace

void Queue(std::function<void()> work) {
  Push(std::move(work), true);
}

void QueueUnlocked(std::function<void()> work) {
  Push(std::move(work), false);
}

void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work) {
  Push(std::move(work), true, prefetch0, prefetch1, true);  // sa2-nx: the game's draws (sa2_renut_wake_batch)
}

void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback) {
  QueueUnlocked([completion_va, fence, after_callback] {
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      // Fences complete in order: behind one still waiting, this one waits too.
      if (g_pending_fences.empty() && after_callback <= g_callbacks_run)
        WriteFence(completion_va, fence);
      else
        g_pending_fences.push_back({completion_va, fence, after_callback});
      wake = g_done_waiters > 0 || DoneNotifyAll();  // sa2-nx
    }
    if (wake)
      g_done_cv.notify_all();
  });
}

void QueueCallbackMarker(uint64_t seq) {
  QueueUnlocked([seq] {
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      g_callbacks_reached = std::max(g_callbacks_reached, seq);
      ++g_fences_done;  // wakes WaitForFenceProgress: there is a callback to run
      wake = g_done_waiters > 0 || DoneNotifyAll();  // sa2-nx
    }
    if (wake)
      g_done_cv.notify_all();
  });
}

uint64_t CallbacksReached() {
  std::lock_guard lock(g_mutex);
  return g_callbacks_reached;
}

void CallbacksRun(uint64_t seq) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    g_callbacks_run = std::max(g_callbacks_run, seq);
    size_t written = 0;
    for (; written < g_pending_fences.size(); ++written) {
      const PendingFence &p = g_pending_fences[written];
      if (p.after_callback > g_callbacks_run)
        break;
      WriteFence(p.completion_va, p.fence);
    }
    g_pending_fences.erase(g_pending_fences.begin(), g_pending_fences.begin() + written);
    wake = g_done_waiters > 0 || DoneNotifyAll();  // sa2-nx
  }
  if (wake)
    g_done_cv.notify_all();
}

bool WaitForFenceProgress(std::chrono::milliseconds timeout) {
  FlushPendingDraws();  // renut_draw_push_batch
  std::unique_lock lock(g_mutex);
  if (!g_running || g_stopping)
    return false;
  const uint64_t seen = g_fences_done;
  WakeForWaitLocked();  // sa2-nx (sa2_renut_wake_batch)
  ++g_done_waiters;  // sa2-nx (sa2_renut_done_notify_waiters)
  g_done_cv.wait_for(lock, timeout,
                     [seen] { return g_fences_done != seen || !g_running || g_stopping; });
  --g_done_waiters;
  return g_running && !g_stopping;
}

// banjo-nx (2026-10-19, input latency, banjo_late_input): the game reads its controller at the start of a frame, and
// when the render thread is the slower of the two its frame then waits: the Swap below waits for the frame before to be
// done. The slack of a frame is that wait plus the delay its read already had: how much later the read could have been
// without the frame reaching the render thread any later. The next frame's first read is delayed by the least slack of
// the last kSlackFrames frames less kLateInputMarginUs (rex::latency::SetFrameReadDelayFunction): a frame whose game
// work runs long eats into the margin, and a run of them shrinks the delay; with the game thread or the frame cap the
// limit there is no wait, and the delay goes to 0.
namespace {
constexpr uint32_t kSlackFrames = 16;
constexpr uint64_t kLateInputMarginUs = 2000;
// banjo-nx (2026-10-19, latency batch 3): the most the read is delayed: 80 % of the game's frame interval (averaged over
// the frames at QueueFrame), at most kLateInputCeilingUs. A fixed 30 ms held it back where the GPU is the limit: the
// console's 18 fps scenes (package 35) delayed 30.0 ms with more slack than that.
constexpr uint64_t kLateInputCeilingUs = 60000;
std::atomic<uint64_t> g_frame_interval_us{0};
uint64_t g_last_queue_us = 0;
uint64_t g_slack_us[kSlackFrames] = {};
uint32_t g_slack_next = 0;
uint32_t g_slack_count = 0;
std::atomic<uint32_t> g_applied_delay_us{0};
std::atomic<uint64_t> g_delay_total_us{0}, g_delay_frames{0};

uint32_t LateInputDelay() {
  if (!banjo::renut_gpu::LateInputOn() || g_slack_count < kSlackFrames) {
    g_applied_delay_us.store(0, std::memory_order_relaxed);
    return 0;
  }
  uint64_t least = UINT64_MAX;
  for (uint64_t s : g_slack_us)
    least = std::min(least, s);
  const uint64_t interval = g_frame_interval_us.load(std::memory_order_relaxed);
  const uint64_t ceiling = std::min(kLateInputCeilingUs, interval * 4 / 5);
  const uint64_t delay = least > kLateInputMarginUs ? std::min(least - kLateInputMarginUs, ceiling) : 0;
  g_applied_delay_us.store(uint32_t(delay), std::memory_order_relaxed);
  g_delay_total_us.fetch_add(delay, std::memory_order_relaxed);
  g_delay_frames.fetch_add(1, std::memory_order_relaxed);
  return uint32_t(delay);
}
}  // namespace

namespace {
std::atomic<uint64_t> g_sync_ns[uint32_t(SyncWait::Count)]{};
std::atomic<uint64_t> g_sync_n[uint32_t(SyncWait::Count)]{};
std::atomic<uint64_t> g_sync_max_ns[uint32_t(SyncWait::Count)]{};
}  // namespace

namespace {
std::atomic<uint64_t> g_sync_total_ns[uint32_t(SyncWait::Count)]{};
std::atomic<uint64_t> g_hitch_n[uint32_t(HitchEvent::Count)]{};
std::atomic<uint64_t> g_hitch_ns[uint32_t(HitchEvent::Count)]{};
}  // namespace

bool OnRenderThread() { return t_render_thread; }

void NoteHitch(HitchEvent kind, uint64_t ns) {
  g_hitch_n[uint32_t(kind)].fetch_add(1, std::memory_order_relaxed);
  g_hitch_ns[uint32_t(kind)].fetch_add(ns, std::memory_order_relaxed);
}

}  // namespace renut::gpu::render_thread
extern "C" void RexIoCumulative(uint64_t *reads, uint64_t *bytes, uint64_t *us) __attribute__((weak));
extern "C" void RexGuestMainWaitCumulative(uint64_t *waits, uint64_t *ns) __attribute__((weak));
#if defined(__SWITCH__)
extern "C" void RexSwitchPerfHitch(uint64_t start, uint64_t end);  // sdk/src/ui/switch_perf.cpp, system ticks
extern "C" void MgrJobReportFrame(double frame_ms) __attribute__((weak));  // mgr_src/mgr_job_report.cpp
extern "C" void RexGuestWaitSpinFrame(double frame_ms);            // sdk/src/core/threading_posix.cpp
#endif
namespace renut::gpu::render_thread {

void OnGameSwapForHitches(double frame_ms) {
  static const int spike_ms = REXCVAR_GET(mgr_spike_ms);
#if defined(__SWITCH__)
  RexGuestWaitSpinFrame(frame_ms);
  if (&MgrJobReportFrame != nullptr)
    MgrJobReportFrame(frame_ms);
  // Switch 2 (2026-12-16, mgr_spike_ms): the frame's window for the stack sampler, which had that section but was never
  // told of a long frame by this renderer. Called right after a late frame's Swap: the window ends now.
  if (spike_ms > 0 && frame_ms >= double(spike_ms)) {
    const uint64_t end = armGetSystemTick();
    const uint64_t length = uint64_t(frame_ms * double(armGetSystemTickFreq()) / 1000.0);
    RexSwitchPerfHitch(end > length ? end - length : 0, end);
  }
#endif
  struct Snapshot {
    uint64_t hitch_n[uint32_t(HitchEvent::Count)] = {}, hitch_ns[uint32_t(HitchEvent::Count)] = {};
    uint64_t sync_ns[uint32_t(SyncWait::Count)] = {};
    uint64_t io_reads = 0, io_bytes = 0, io_us = 0;
    uint64_t main_waits = 0, main_wait_ns = 0;
  };
  static Snapshot last;
  static uint32_t logged = 0;
  Snapshot now;
  for (uint32_t k = 0; k < uint32_t(HitchEvent::Count); ++k) {
    now.hitch_n[k] = g_hitch_n[k].load(std::memory_order_relaxed);
    now.hitch_ns[k] = g_hitch_ns[k].load(std::memory_order_relaxed);
  }
  for (uint32_t k = 0; k < uint32_t(SyncWait::Count); ++k)
    now.sync_ns[k] = g_sync_total_ns[k].load(std::memory_order_relaxed);
  if (&RexIoCumulative != nullptr)
    RexIoCumulative(&now.io_reads, &now.io_bytes, &now.io_us);
  if (&RexGuestMainWaitCumulative != nullptr)
    RexGuestMainWaitCumulative(&now.main_waits, &now.main_wait_ns);
  if (frame_ms >= (spike_ms > 0 ? double(spike_ms) : 50.0) && logged < (spike_ms > 0 ? 2000u : 400u)) {
    ++logged;
    auto d = [](uint64_t a, uint64_t b) { return a - b; };
    auto ms = [](uint64_t ns) { return double(ns) / 1e6; };
    constexpr uint32_t PR = uint32_t(HitchEvent::PipelineRender), PO = uint32_t(HitchEvent::PipelineOther),
                       TU = uint32_t(HitchEvent::TextureUpload);
    REXLOG_INFO("[hitch] game frame {:.1f} ms: pipelines built on the render thread {} ({:.1f} ms), elsewhere {} "
                "({:.1f} ms); textures uploaded {} ({:.1f} ms recording); file reads {} ({:.1f} MB, {:.1f} ms); "
                "game thread waited for the render thread {:.1f} ms, in BlockOnFence {:.1f} ms; render thread waited "
                "for the GPU {:.1f} ms, submit-and-wait {:.1f} ms; the game's main thread in guest waits and sleeps {} "
                "({:.1f} ms), so working {:.1f} ms",
                frame_ms, d(now.hitch_n[PR], last.hitch_n[PR]), ms(d(now.hitch_ns[PR], last.hitch_ns[PR])),
                d(now.hitch_n[PO], last.hitch_n[PO]), ms(d(now.hitch_ns[PO], last.hitch_ns[PO])),
                d(now.hitch_n[TU], last.hitch_n[TU]), ms(d(now.hitch_ns[TU], last.hitch_ns[TU])),
                d(now.io_reads, last.io_reads), double(d(now.io_bytes, last.io_bytes)) / 1048576.0,
                double(d(now.io_us, last.io_us)) / 1000.0, ms(d(now.sync_ns[0], last.sync_ns[0])),
                ms(d(now.sync_ns[1], last.sync_ns[1])), ms(d(now.sync_ns[2], last.sync_ns[2])),
                ms(d(now.sync_ns[3], last.sync_ns[3])), d(now.main_waits, last.main_waits),
                ms(d(now.main_wait_ns, last.main_wait_ns)),
                frame_ms - ms(d(now.main_wait_ns, last.main_wait_ns)) - ms(d(now.sync_ns[0], last.sync_ns[0])) -
                    ms(d(now.sync_ns[1], last.sync_ns[1])));
  }
  last = now;
}

void NoteSyncWait(SyncWait kind, uint64_t ns) {
  const uint32_t k = uint32_t(kind);
  g_sync_total_ns[k].fetch_add(ns, std::memory_order_relaxed);
  g_sync_ns[k].fetch_add(ns, std::memory_order_relaxed);
  g_sync_n[k].fetch_add(1, std::memory_order_relaxed);
  uint64_t max = g_sync_max_ns[k].load(std::memory_order_relaxed);
  while (ns > max && !g_sync_max_ns[k].compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
  }
}

std::string SyncReport() {
  static const char *const kNames[] = {"game thread waiting for the render thread (frame queue)",
                                       "game thread in BlockOnFence", "render thread waiting for the GPU (slot)",
                                       "render thread submit-and-wait (memexport, readback)"};
  std::string out;
  for (uint32_t k = 0; k < uint32_t(SyncWait::Count); ++k) {
    const uint64_t ns = g_sync_ns[k].exchange(0, std::memory_order_relaxed);
    const uint64_t n = g_sync_n[k].exchange(0, std::memory_order_relaxed);
    const uint64_t max = g_sync_max_ns[k].exchange(0, std::memory_order_relaxed);
    out += fmt::format("{}{}: {} waits, {:.1f} ms (max {:.2f} ms)", k ? "; " : "", kNames[k], n, double(ns) / 1e6,
                       double(max) / 1e6);
  }
  return out;
}

void InstallLateInput() {
  rex::latency::SetFrameReadDelayFunction(&LateInputDelay);
  // sa2-nx (2026-10-20): SA2's SDK did not call the delay or the probe at the controller reads (banjo-nx's input system
  // does), so late input never ran on SA2: the read hook does both now.
  rex::input::SetReadHook([] {
    rex::latency::BeforeInputRead();
    rex::latency::NoteInputRead();
  });
}

std::string LateInputReport() {
  const uint64_t frames = g_delay_frames.exchange(0, std::memory_order_relaxed);
  const uint64_t total = g_delay_total_us.exchange(0, std::memory_order_relaxed);
  return frames ? fmt::format("late input: the first controller read of a frame delayed {:.1f} ms on average ({} "
                              "frames)",
                              double(total) / 1000.0 / double(frames), frames)
                : std::string("late input: no delay");
}

uint64_t QueueFrame(std::function<void()> work) {
  {
    std::lock_guard lock(g_mutex);
    ++g_frames_queued;
  }
  QueueUnlocked([work = std::move(work)] {
    work();
    // The frame's work includes this item's (the present); Run adds the whole
    // item afterwards, so what is left of it counts to the next frame.
    const Clock::duration so_far = Clock::now() - g_item_start;
    const double busy_ms =
        std::chrono::duration<double, std::milli>(g_busy + so_far - g_waited).count();
    g_busy = -so_far;
    g_waited = {};
    frame_stats::OnRenderThreadFrame(busy_ms);
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      ++g_frames_done;
      wake = g_done_waiters > 0 || DoneNotifyAll();  // sa2-nx
    }
    if (wake)
      g_done_cv.notify_all();
  });
  const auto waiting = std::chrono::steady_clock::now();
  std::unique_lock lock(g_mutex);
  WakeForWaitLocked();  // sa2-nx (sa2_renut_wake_batch)
  ++g_done_waiters;  // sa2-nx (sa2_renut_done_notify_waiters)
  static const uint64_t frames_ahead = uint64_t(std::clamp(REXCVAR_GET(renut_frames_ahead), 1, 3));
  g_done_cv.wait(lock, [] {
    return !g_running || g_stopping || g_frames_queued - g_frames_done <= frames_ahead;
  });
  --g_done_waiters;
  const uint64_t done = g_frames_done;
  lock.unlock();
  const auto waited = std::chrono::steady_clock::now() - waiting;
  NoteSyncWait(SyncWait::FrameQueue, uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count()));
  frame_stats::OnGameThreadWait(std::chrono::duration<double, std::milli>(waited).count());
  // banjo-nx (2026-10-19, banjo_late_input): this frame's slack (the game thread only: one Swap at a time).
  {
    // The game's frame interval (the game thread only), averaged over about 16 frames.
    const uint64_t at = uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    if (g_last_queue_us && at > g_last_queue_us) {
      const uint64_t gap = std::min<uint64_t>(at - g_last_queue_us, 1'000'000);
      const uint64_t avg = g_frame_interval_us.load(std::memory_order_relaxed);
      g_frame_interval_us.store(avg ? avg + (int64_t(gap) - int64_t(avg)) / 16 : gap, std::memory_order_relaxed);
    }
    g_last_queue_us = at;
  }
  g_slack_us[g_slack_next] =
      uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(waited).count()) +
      g_applied_delay_us.exchange(0, std::memory_order_relaxed);
  g_slack_next = (g_slack_next + 1) % kSlackFrames;
  g_slack_count = std::min(g_slack_count + 1, kSlackFrames);
  return done;
}

uint64_t FramesDone() {
  std::lock_guard lock(g_mutex);
  return g_frames_done;
}

void Drain() {
  FlushPendingDraws();  // renut_draw_push_batch
  std::unique_lock lock(g_mutex);
  if (!g_running || std::this_thread::get_id() == g_thread_id)
    return;
  const uint64_t target = g_items_queued;
  WakeForWaitLocked();  // sa2-nx (sa2_renut_wake_batch)
  ++g_done_waiters;  // sa2-nx (sa2_renut_done_notify_waiters)
  g_done_cv.wait(lock, [target] { return !g_running || g_items_done >= target; });
  --g_done_waiters;
}

namespace {
struct Stage {
  const char *name;
  double ms;
};
Stage g_stages[24];
uint32_t g_stage_count = 0;
bool g_stages_open = false;
Clock::time_point g_stage_last{}, g_stage_frame_end{};
double g_stage_busy_ms = 0.0, g_stage_waited_ms = 0.0;
double StageMs(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
}  // namespace

void StageStart() {
  static const bool on = REXCVAR_GET(mgr_slow_frame_ms) > 0;
  if (!on)
    return;
  g_stage_count = 0;
  g_stages_open = true;
  g_stage_last = Clock::now();
  // The items before this one since the last frame's end: recording, the waits in them apart.
  g_stage_busy_ms = StageMs(g_busy + (g_stage_last - g_item_start));
  g_stage_waited_ms = StageMs(g_waited);
}

void StageMark(const char *name) {
  if (!g_stages_open || !t_render_thread)
    return;
  const Clock::time_point now = Clock::now();
  if (g_stage_count < std::size(g_stages))
    g_stages[g_stage_count++] = {name, StageMs(now - g_stage_last)};
  g_stage_last = now;
}

void StageEnd(uint64_t swap) {
  if (!g_stages_open)
    return;
  g_stages_open = false;
  static const double limit = double(REXCVAR_GET(mgr_slow_frame_ms));
  static uint32_t in_a_row = 0, lines = 0;
  static uint64_t slow = 0;
  const Clock::time_point now = Clock::now();
  const double total = g_stage_frame_end == Clock::time_point{} ? 0.0 : StageMs(now - g_stage_frame_end);
  g_stage_frame_end = now;
  if (total < limit) {
    in_a_row = 0;
    return;
  }
  ++slow;
  // Not a loading or a 30 fps scene's every frame.
  if (++in_a_row > 2 || lines >= 1500)
    return;
  ++lines;
  double stages = 0.0;
  std::string out;
  for (uint32_t i = 0; i < g_stage_count; ++i) {
    stages += g_stages[i].ms;
    if (g_stages[i].ms >= 0.3)
      out += fmt::format("; {} {:.1f}", g_stages[i].name, g_stages[i].ms);
  }
  RGPU_INFO("[slow frame] swap {} (of 60: {}, of 120: {}), slow ones so far {}: {:.1f} ms since the last end; nothing to "
            "do {:.1f}; recording {:.1f}, waits in it {:.1f}{}",
            swap, swap % 60, swap % 120, slow, total, std::max(0.0, total - stages - g_stage_busy_ms),
            g_stage_busy_ms - g_stage_waited_ms, g_stage_waited_ms, out);
}

WaitScope::WaitScope() : start_(Clock::now()), counted_(t_render_thread) {}

WaitScope::~WaitScope() {
  if (counted_)
    g_waited += Clock::now() - start_;
}

void Stop() {
  {
    std::lock_guard lock(g_mutex);
    if (!g_running || g_stopping)
      return;
    g_stopping = true;
  }
  g_work_cv.notify_all();
  g_done_cv.notify_all();
}

} // namespace renut::gpu::render_thread
