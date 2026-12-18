// banjo-nx (package 28b): banjo_renut_record_worker. See banjo_renut_record.h.
#include "renut_engine/gpu/banjo_renut_record.h"

#include <atomic>
#include <algorithm>
#include <unordered_set>
#include <unordered_map>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#include <plume_render_interface.h>
#include <plume_vulkan.h>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "cpu/banjo_enhancements.h"
#include "me/me_platform_compat.h"  // RexSwitchPinCurrentThreadToCore and the priority helper (no-ops off the Switch)
#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"

REXCVAR_DEFINE_BOOL(banjo_renut_record_worker, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28b): its command recording split across two threads, as banjo-nx's "
                    "renderer's deferred recording: the render thread records into a proxy (each plume call copied "
                    "into a command stream) and a worker on another core plays it on the real command list in the "
                    "same order, so plume's and NVK's recording work (a quarter of the render thread on the console) "
                    "leaves the render thread. The list is ended and submitted once the worker has played all of it. "
                    "Same commands, same order. CPU group; in-run A/B target 14");
// Switch 2 (2026-12-14): core 5, not core 0. Core 0 is the game's main thread's, and the worker (0x2D) preempted it:
// 1-2 ms a frame in heavy scenes, on the thread with the least margin. The Switch 1's bound (2) is lifted.
#if defined(__SWITCH2__)
#define BANJO_RECORD_WORKER_CORE 5
#define BANJO_RECORD_WORKER_CORE_MAX 5
#else
#define BANJO_RECORD_WORKER_CORE 0
#define BANJO_RECORD_WORKER_CORE_MAX 2
#endif
REXCVAR_DEFINE_INT32(banjo_renut_record_worker_core, BANJO_RECORD_WORKER_CORE, "Banjo",
                     "Renut's renderer, the Switch: the core of banjo_renut_record_worker's thread (-1: not pinned; "
                     "the render thread has banjo_ring_core, the pipeline workers banjo_background_compile_core)")
    .range(-1, BANJO_RECORD_WORKER_CORE_MAX);
REXCVAR_DECLARE(bool, banjo_cpu_verify);

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchPerfNameCurrentThread(const char* name);  // sdk/src/ui/switch_perf.cpp
#endif

// Switch 2 (2026-12-16): see CostProbeNext (banjo_renut_record.h).
REXCVAR_DEFINE_INT32(renut_cost_probe, 0, "Banjo/Diagnostics",
                     "With banjo_renut_ab_target = 20: the kind of command the A/B's off half plays twice, to measure "
                     "what it costs NVK: 1 pipeline, 2 push constants, 3 dynamic descriptor sets, 4 vertex buffers, "
                     "5 index buffer, 6 barriers, 7 each in turn (a kind per 10 s [renut A/B] line, [probe] names it), "
                     "8 depth-only draws drawn twice (no colour, stencil or memexport: the same image), 9 the same but the "
                     "second time with their first primitive only (a draw's fixed cost), 10 8 and 9 in turn, 11 8 and an empty "
                     "scissor (vertices only) in turn, 12 under an empty scissor in turn: the draw, every index 0 "
                     "(primitives only), each vertex once (no index buffer)")
    .range(0, 12)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace banjo::renut_gpu::record {
namespace {

constexpr int kWorkerPriority = 0x2D;          // just below the render thread (0x2C), above the game's threads (0x3B)
constexpr size_t kChunkBytes = 256u << 10;     // a chunk of the stream (a command never spans two)
constexpr size_t kPublishBytes = 64u << 10;    // handed to the worker once this much is recorded...
constexpr uint32_t kPublishCommands = 384;     // ...or this many commands (so it starts early in each list; the PC
                                               // run at 96 woke the worker about 70 times a frame)

enum Op : uint16_t {
  kBegin, kEnd, kBarriers, kDispatch, kDraw, kDrawIndexed, kSetPipeline, kSetComputeLayout, kSetComputePush,
  kSetComputeSet, kSetGraphicsLayout, kSetGraphicsPush, kSetGraphicsSet, kSetGraphicsSetDynamic, kSetRootDescriptor,
  kSetIndexBuffer, kSetVertexBuffers, kSetViewports, kSetScissors, kSetFramebuffer, kSetDepthBias,
  kSetStencilReference, kClearColor, kClearDepthStencil, kCopyBufferRegion, kCopyTextureRegion, kCopyBuffer,
  kCopyTexture, kResolveTexture, kResolveTextureRegion, kDiscardTexture, kResetQueryPool, kWriteTimestamp,
  kBlendConstants, kSetGraphicsSetsDynamic, kOpCount
};

struct Header {
  uint16_t op;
  uint16_t pad;
  uint32_t size;  // the whole command, a multiple of 8
};

template <typename T>
constexpr bool kPod = std::is_trivially_copyable_v<T>;
static_assert(kPod<plume::RenderBufferBarrier> && kPod<plume::RenderTextureBarrier> &&
              kPod<plume::RenderTextureCopyLocation> && kPod<plume::RenderVertexBufferView> &&
              kPod<plume::RenderInputSlot> && kPod<plume::RenderIndexBufferView> && kPod<plume::RenderViewport> &&
              kPod<plume::RenderRect> && kPod<plume::RenderBox> && kPod<plume::RenderColor> &&
              kPod<plume::RenderBufferReference>, "the proxy copies these as bytes");

struct Chunk {
  std::unique_ptr<uint8_t[]> bytes{new uint8_t[kChunkBytes]};
  size_t used = 0;
  plume::RenderCommandList *target = nullptr;  // the real list the chunk's commands are for
};

// Render thread -> worker.
std::mutex g_mutex;
std::condition_variable g_work;   // a chunk queued, or stopping
std::condition_variable g_done;   // a chunk played
std::deque<Chunk *> g_queue;
std::vector<Chunk *> g_free;
bool g_worker_waiting = false;
bool g_stop = false;
bool g_started = false;
bool g_exited = false;  // the worker returned (after a stop with everything played)
uint64_t g_published = 0;  // chunks handed over (render thread, under g_mutex)
uint64_t g_played = 0;     // chunks played (worker, under g_mutex)

// Statistics.
std::atomic<uint64_t> g_commands{0}, g_chunks{0}, g_drains{0}, g_drain_wait_us{0}, g_worker_busy_us{0}, g_lists{0},
    g_direct_lists{0}, g_wakes{0};

bool On() {
  static const bool on = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_record_worker));
  return on && RecordWorkerAbOn();
}

void Play(plume::RenderCommandList *cmd, const uint8_t *p, const uint8_t *end);

void Worker() {
#if REX_PLATFORM_SWITCH
  const int core = REXCVAR_GET(banjo_renut_record_worker_core);
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kWorkerPriority);
  RexSwitchPerfNameCurrentThread("renut record");
  const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(core);
  REXLOG_INFO("[renut] record worker at priority 0x{:X}{}, {}", kWorkerPriority, priority_ok ? "" : " (NOT accepted)",
              core < 0 ? std::string("not pinned") : fmt::format("core {}{}", core, core_ok ? "" : " (NOT accepted)"));
#endif
  for (;;) {
    Chunk *c = nullptr;
    {
      std::unique_lock lock(g_mutex);
      while (g_queue.empty() && !g_stop) {
        g_worker_waiting = true;
        g_work.wait(lock);
        g_worker_waiting = false;
      }
      if (g_queue.empty()) {
        g_exited = true;  // stopping, and everything is played
        g_done.notify_all();
        return;
      }
      c = g_queue.front();
      g_queue.pop_front();
    }
    const auto t0 = std::chrono::steady_clock::now();
    Play(c->target, c->bytes.get(), c->bytes.get() + c->used);
    g_worker_busy_us.fetch_add(
        uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()),
        std::memory_order_relaxed);
    {
      std::lock_guard lock(g_mutex);
      c->used = 0;
      g_free.push_back(c);
      ++g_played;
    }
    g_done.notify_all();
  }
}

template <typename T>
const T &At(const uint8_t *&p) {
  const T &v = *reinterpret_cast<const T *>(p);
  p += (sizeof(T) + 7) & ~size_t(7);
  return v;
}

template <typename T>
const T *Array(const uint8_t *&p, uint32_t count) {
  const T *v = count ? reinterpret_cast<const T *>(p) : nullptr;
  p += (sizeof(T) * count + 7) & ~size_t(7);
  return v;
}

struct Barriers { plume::RenderBarrierStages stages; uint32_t buffers, textures; };
struct U32x4 { uint32_t a, b, c, d; };
struct DrawIndexed { uint32_t count, instances, first; int32_t base; uint32_t first_instance; };
struct Ptr { const void *p; };
struct PushHead { uint32_t range, offset, size; };
struct SetHead { void *set; uint32_t index, count; };
struct RootHead { plume::RenderBufferReference ref; uint32_t index; };
struct VbHead { uint32_t start, count, has_slots; };
struct CountHead { uint32_t count; };
struct DepthBias { float bias, clamp, slope; };
struct ClearColorHead { uint32_t attachment; plume::RenderColor color; uint32_t rects; };
struct ClearDepthHead { uint32_t depth, stencil; float value; uint32_t stencil_value, rects; };
struct CopyBufferRegion { plume::RenderBufferReference dst, src; uint64_t size; };
struct CopyTextureRegionHead { plume::RenderTextureCopyLocation dst, src; uint32_t x, y, z, has_box; };
struct TwoPtr { const void *a, *b; };
struct ResolveRegionHead { const plume::RenderTexture *dst; uint32_t x, y; const plume::RenderTexture *src;
                           uint32_t has_rect; plume::RenderResolveMode mode; };
struct QueryHead { const plume::RenderQueryPool *pool; uint32_t first, count; };
struct Floats4 { float v[4]; };

// Switch 2 (2026-12-14): the commands played, by kind, for the per-draw cost work (what a draw costs NVK).
std::atomic<uint64_t> g_op_counts[kOpCount]{};

// Switch 2 (2026-12-16): renut_cost_probe (banjo_renut_record.h). The kind now probed: 1 pipeline, 2 push constants,
// 3 dynamic descriptor sets (one or several), 4 vertex buffers, 5 index buffer, 6 barriers (again with the same
// textures and layouts: plume knows they are there already, so only the ordering is repeated).
std::atomic<int> g_probe_kind{0};
const char *ProbeName(int k) {
  switch (k) {
  case 1: return "pipeline";
  case 2: return "push constants";
  case 3: return "dynamic descriptor sets";
  case 4: return "vertex buffers";
  case 5: return "index buffer";
  case 6: return "barriers";
  case 7: return "depth-only draws";
  case 8: return "depth-only draws, the second time their first primitive only";
  case 9: return "depth-only draws, the second time under an empty scissor (vertices only)";
  case 10: return "depth-only draws, the second time under an empty scissor with every index 0 (primitives only)";
  case 11: return "depth-only draws, the second time under an empty scissor with each vertex once (no index buffer)";
  default: return "none";
  }
}
int ProbeKindOf(uint32_t op) {
  switch (Op(op)) {
  case kSetPipeline: return 1;
  case kSetGraphicsPush: return 2;
  case kSetGraphicsSetDynamic:
  case kSetGraphicsSetsDynamic: return 3;
  case kSetVertexBuffers: return 4;
  case kSetIndexBuffer: return 5;
  case kBarriers: return 6;
  default: return 0;
  }
}

void Play(plume::RenderCommandList *cmd, const uint8_t *p, const uint8_t *end) {
  uint64_t counts[kOpCount] = {};
  struct Flush {
    uint64_t *c;
    ~Flush() {
      for (int i = 0; i < kOpCount; ++i)
        if (c[i])
          g_op_counts[i].fetch_add(c[i], std::memory_order_relaxed);
    }
  } flush{counts};
  // Switch 2 (renut_cost_probe): the off half of A/B target 20 plays the probed kind twice.
  const int probe = g_ab_off.load(std::memory_order_relaxed) == 20 ? g_probe_kind.load(std::memory_order_relaxed) : 0;
  while (p < end) {
    const Header &h = *reinterpret_cast<const Header *>(p);
    const uint8_t *next = p + h.size;
    if (h.op < kOpCount)
      ++counts[h.op];
    p += sizeof(Header);
    const int plays = probe && ProbeKindOf(h.op) == probe ? 2 : 1;
    const uint8_t *const args = p;
    for (int play = 0; play < plays; ++play) {
    p = args;
    switch (Op(h.op)) {
    case kBegin: cmd->begin(); break;
    case kEnd: cmd->end(); break;
    case kBarriers: {
      const Barriers &b = At<Barriers>(p);
      const auto *bb = Array<plume::RenderBufferBarrier>(p, b.buffers);
      const auto *tb = Array<plume::RenderTextureBarrier>(p, b.textures);
      cmd->barriers(b.stages, bb, b.buffers, tb, b.textures);
      break;
    }
    case kDispatch: { const U32x4 &d = At<U32x4>(p); cmd->dispatch(d.a, d.b, d.c); break; }
    case kDraw: { const U32x4 &d = At<U32x4>(p); cmd->drawInstanced(d.a, d.b, d.c, d.d); break; }
    case kDrawIndexed: {
      const DrawIndexed &d = At<DrawIndexed>(p);
      cmd->drawIndexedInstanced(d.count, d.instances, d.first, d.base, d.first_instance);
      break;
    }
    case kSetPipeline: {
      auto *pipeline = static_cast<const plume::RenderPipeline *>(At<Ptr>(p).p);
      // banjo_renut_tuning's NVK prefetch hint (the Switch), on the core that binds.
      banjo::renut_gpu::BeforePipelineBind(const_cast<plume::RenderPipeline *>(pipeline));
      cmd->setPipeline(pipeline);
      break;
    }
    case kSetComputeLayout:
      cmd->setComputePipelineLayout(static_cast<const plume::RenderPipelineLayout *>(At<Ptr>(p).p));
      break;
    case kSetGraphicsLayout:
      cmd->setGraphicsPipelineLayout(static_cast<const plume::RenderPipelineLayout *>(At<Ptr>(p).p));
      break;
    case kSetComputePush:
    case kSetGraphicsPush: {
      const PushHead &ph = At<PushHead>(p);
      const uint8_t *data = Array<uint8_t>(p, ph.size);
      if (h.op == kSetComputePush)
        cmd->setComputePushConstants(ph.range, data, ph.offset, ph.size);
      else
        cmd->setGraphicsPushConstants(ph.range, data, ph.offset, ph.size);
      break;
    }
    case kSetComputeSet:
    case kSetGraphicsSet: {
      const SetHead &s = At<SetHead>(p);
      auto *set = static_cast<plume::RenderDescriptorSet *>(s.set);
      if (h.op == kSetComputeSet)
        cmd->setComputeDescriptorSet(set, s.index);
      else
        cmd->setGraphicsDescriptorSet(set, s.index);
      break;
    }
    case kSetGraphicsSetDynamic: {
      const SetHead &s = At<SetHead>(p);
      const uint32_t *offsets = Array<uint32_t>(p, s.count);
      cmd->setGraphicsDescriptorSetDynamic(static_cast<plume::RenderDescriptorSet *>(s.set), s.index, offsets, s.count);
      break;
    }
    case kSetGraphicsSetsDynamic: {
      const SetHead &s = At<SetHead>(p);  // set: unused; index: the first set; count: the sets
      const auto *sets = Array<plume::RenderDescriptorSet *>(p, s.count);
      const uint32_t *offsets = Array<uint32_t>(p, s.count);
      cmd->setGraphicsDescriptorSetsDynamic(sets, s.index, s.count, offsets);
      break;
    }
    case kSetRootDescriptor: { const RootHead &r = At<RootHead>(p); cmd->setGraphicsRootDescriptor(r.ref, r.index); break; }
    case kSetIndexBuffer: {
      const auto &v = At<plume::RenderIndexBufferView>(p);
      cmd->setIndexBuffer(&v);
      break;
    }
    case kSetVertexBuffers: {
      const VbHead &v = At<VbHead>(p);
      const auto *views = Array<plume::RenderVertexBufferView>(p, v.count);
      const auto *slots = v.has_slots ? Array<plume::RenderInputSlot>(p, v.count) : nullptr;
      cmd->setVertexBuffers(v.start, views, v.count, slots);
      break;
    }
    case kSetViewports: {
      const uint32_t n = At<CountHead>(p).count;
      cmd->setViewports(Array<plume::RenderViewport>(p, n), n);
      break;
    }
    case kSetScissors: {
      const uint32_t n = At<CountHead>(p).count;
      cmd->setScissors(Array<plume::RenderRect>(p, n), n);
      break;
    }
    case kSetFramebuffer: cmd->setFramebuffer(static_cast<const plume::RenderFramebuffer *>(At<Ptr>(p).p)); break;
    case kSetDepthBias: { const DepthBias &d = At<DepthBias>(p); cmd->setDepthBias(d.bias, d.clamp, d.slope); break; }
    case kSetStencilReference: cmd->setStencilReference(At<CountHead>(p).count); break;
    case kClearColor: {
      const ClearColorHead &c = At<ClearColorHead>(p);
      cmd->clearColor(c.attachment, c.color, Array<plume::RenderRect>(p, c.rects), c.rects);
      break;
    }
    case kClearDepthStencil: {
      const ClearDepthHead &c = At<ClearDepthHead>(p);
      cmd->clearDepthStencil(c.depth != 0, c.stencil != 0, c.value, c.stencil_value,
                             Array<plume::RenderRect>(p, c.rects), c.rects);
      break;
    }
    case kCopyBufferRegion: {
      const CopyBufferRegion &c = At<CopyBufferRegion>(p);
      cmd->copyBufferRegion(c.dst, c.src, c.size);
      break;
    }
    case kCopyTextureRegion: {
      const CopyTextureRegionHead &c = At<CopyTextureRegionHead>(p);
      const plume::RenderBox *box = c.has_box ? &At<plume::RenderBox>(p) : nullptr;
      cmd->copyTextureRegion(c.dst, c.src, c.x, c.y, c.z, box);
      break;
    }
    case kCopyBuffer: {
      const TwoPtr &t = At<TwoPtr>(p);
      cmd->copyBuffer(static_cast<const plume::RenderBuffer *>(t.a), static_cast<const plume::RenderBuffer *>(t.b));
      break;
    }
    case kCopyTexture:
    case kResolveTexture: {
      const TwoPtr &t = At<TwoPtr>(p);
      const auto *a = static_cast<const plume::RenderTexture *>(t.a);
      const auto *b = static_cast<const plume::RenderTexture *>(t.b);
      if (h.op == kCopyTexture)
        cmd->copyTexture(a, b);
      else
        cmd->resolveTexture(a, b);
      break;
    }
    case kResolveTextureRegion: {
      const ResolveRegionHead &r = At<ResolveRegionHead>(p);
      const plume::RenderRect *rect = r.has_rect ? &At<plume::RenderRect>(p) : nullptr;
      cmd->resolveTextureRegion(r.dst, r.x, r.y, r.src, rect, r.mode);
      break;
    }
    case kDiscardTexture: cmd->discardTexture(static_cast<const plume::RenderTexture *>(At<Ptr>(p).p)); break;
    case kResetQueryPool: { const QueryHead &q = At<QueryHead>(p); cmd->resetQueryPool(q.pool, q.first, q.count); break; }
    case kWriteTimestamp: { const QueryHead &q = At<QueryHead>(p); cmd->writeTimestamp(q.pool, q.first); break; }
    case kBlendConstants: {
      const Floats4 &f = At<Floats4>(p);
      VkCommandBuffer vk = static_cast<plume::VulkanCommandList *>(cmd)->vk;
      if (vk && vkCmdSetBlendConstants)
        vkCmdSetBlendConstants(vk, f.v);
      break;
    }
    default:
      REXLOG_ERROR("[renut] record worker: unknown command {}", h.op);
      return;
    }
    }  // plays (renut_cost_probe)
    p = next;
  }
}

// The proxy. Render thread only.
class Recorder final : public plume::RenderCommandList {
public:
  plume::RenderCommandList *real = nullptr;

  // Makes room for a command of 'payload' bytes and returns where its payload goes.
  uint8_t *Emit(Op op, size_t payload) {
    const size_t size = sizeof(Header) + ((payload + 7) & ~size_t(7));
    if (!cur_ || cur_->used + size > kChunkBytes)
      Publish(true);
    uint8_t *p = cur_->bytes.get() + cur_->used;
    Header &h = *reinterpret_cast<Header *>(p);
    h.op = op;
    h.pad = 0;
    h.size = uint32_t(size);
    cur_->used += size;
    ++commands_;
    return p + sizeof(Header);
  }

  template <typename T>
  static uint8_t *Put(uint8_t *p, const T &v) {
    std::memcpy(p, &v, sizeof(T));
    return p + ((sizeof(T) + 7) & ~size_t(7));
  }
  template <typename T>
  static uint8_t *PutArray(uint8_t *p, const T *v, uint32_t n) {
    if (n)
      std::memcpy(p, v, sizeof(T) * n);
    return p + ((sizeof(T) * n + 7) & ~size_t(7));
  }
  template <typename T>
  static constexpr size_t Size(uint32_t n = 1) {
    return (sizeof(T) * n + 7) & ~size_t(7);
  }

  // Hands the recorded chunk to the worker (always when 'full'; else once enough is recorded).
  void Publish(bool full) {
    if (cur_ && cur_->used && (full || cur_->used >= kPublishBytes || commands_ >= kPublishCommands)) {
      Chunk *c = cur_;
      cur_ = nullptr;
      c->target = real;  // every command since the last hand-over is for the list open now (Wrap)
      bool wake;
      {
        std::lock_guard lock(g_mutex);
        g_queue.push_back(c);
        ++g_published;
        wake = g_worker_waiting;
      }
      if (wake) {
        g_work.notify_one();
        g_wakes.fetch_add(1, std::memory_order_relaxed);
      }
      g_chunks.fetch_add(1, std::memory_order_relaxed);
      g_commands.fetch_add(commands_, std::memory_order_relaxed);
      commands_ = 0;
    }
    if (!cur_) {
      std::lock_guard lock(g_mutex);
      if (!g_free.empty()) {
        cur_ = g_free.back();
        g_free.pop_back();
      }
    }
    if (!cur_)
      cur_ = new Chunk();
  }

  void Drain() {
    Publish(true);
    const auto t0 = std::chrono::steady_clock::now();
    {
      std::unique_lock lock(g_mutex);
      if (g_played != g_published) {
        ::renut::gpu::render_thread::WaitScope wait;
        g_done.wait(lock, [] { return g_played == g_published; });
      }
    }
    g_drains.fetch_add(1, std::memory_order_relaxed);
    g_drain_wait_us.fetch_add(
        uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()),
        std::memory_order_relaxed);
  }

  // A command ends; it goes out once the chunk has enough (the worker starts early in a list).
  void Done() { Publish(false); }

  void begin() override { Emit(kBegin, 0); Done(); }
  void end() override { Emit(kEnd, 0); Done(); }
  void barriers(plume::RenderBarrierStages stages, const plume::RenderBufferBarrier *bb, uint32_t bn,
                const plume::RenderTextureBarrier *tb, uint32_t tn) override {
    uint8_t *p = Emit(kBarriers, Size<Barriers>() + Size<plume::RenderBufferBarrier>(bn) +
                                     Size<plume::RenderTextureBarrier>(tn));
    p = Put(p, Barriers{stages, bn, tn});
    p = PutArray(p, bb, bn);
    PutArray(p, tb, tn);
    Done();
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override {
    Put(Emit(kDispatch, Size<U32x4>()), U32x4{x, y, z, 0});
    Done();
  }
  void traceRays(uint32_t, uint32_t, uint32_t, plume::RenderBufferReference,
                 const plume::RenderShaderBindingGroupsInfo &) override {
    Unsupported("traceRays");
  }
  void drawInstanced(uint32_t a, uint32_t b, uint32_t c, uint32_t d) override {
    Put(Emit(kDraw, Size<U32x4>()), U32x4{a, b, c, d});
    Done();
  }
  void drawIndexedInstanced(uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) override {
    Put(Emit(kDrawIndexed, Size<DrawIndexed>()), DrawIndexed{a, b, c, d, e});
    Done();
  }
  void setPipeline(const plume::RenderPipeline *pipeline) override { PutPtr(kSetPipeline, pipeline); }
  void setComputePipelineLayout(const plume::RenderPipelineLayout *l) override { PutPtr(kSetComputeLayout, l); }
  void setComputePushConstants(uint32_t range, const void *data, uint32_t offset, uint32_t size) override {
    Push(kSetComputePush, range, data, offset, size);
  }
  void setComputeDescriptorSet(plume::RenderDescriptorSet *set, uint32_t index) override {
    Put(Emit(kSetComputeSet, Size<SetHead>()), SetHead{set, index, 0});
    Done();
  }
  void setGraphicsPipelineLayout(const plume::RenderPipelineLayout *l) override { PutPtr(kSetGraphicsLayout, l); }
  void setGraphicsPushConstants(uint32_t range, const void *data, uint32_t offset, uint32_t size) override {
    Push(kSetGraphicsPush, range, data, offset, size);
  }
  void setGraphicsDescriptorSet(plume::RenderDescriptorSet *set, uint32_t index) override {
    Put(Emit(kSetGraphicsSet, Size<SetHead>()), SetHead{set, index, 0});
    Done();
  }
  void setGraphicsDescriptorSetDynamic(plume::RenderDescriptorSet *set, uint32_t index, const uint32_t *offsets,
                                       uint32_t count) override {
    uint8_t *p = Emit(kSetGraphicsSetDynamic, Size<SetHead>() + Size<uint32_t>(count));
    p = Put(p, SetHead{set, index, count});
    PutArray(p, offsets, count);
    Done();
  }
  void setGraphicsDescriptorSetsDynamic(plume::RenderDescriptorSet *const *sets, uint32_t first, uint32_t count,
                                        const uint32_t *offsets) override {
    uint8_t *p = Emit(kSetGraphicsSetsDynamic,
                      Size<SetHead>() + Size<plume::RenderDescriptorSet *>(count) + Size<uint32_t>(count));
    p = Put(p, SetHead{nullptr, first, count});
    p = PutArray(p, sets, count);
    PutArray(p, offsets, count);
    Done();
  }
  void setGraphicsRootDescriptor(plume::RenderBufferReference ref, uint32_t index) override {
    Put(Emit(kSetRootDescriptor, Size<RootHead>()), RootHead{ref, index});
    Done();
  }
  void setRaytracingPipelineLayout(const plume::RenderPipelineLayout *) override { Unsupported("raytracing"); }
  void setRaytracingPushConstants(uint32_t, const void *, uint32_t, uint32_t) override { Unsupported("raytracing"); }
  void setRaytracingDescriptorSet(plume::RenderDescriptorSet *, uint32_t) override { Unsupported("raytracing"); }
  void setIndexBuffer(const plume::RenderIndexBufferView *view) override {
    Put(Emit(kSetIndexBuffer, Size<plume::RenderIndexBufferView>()), *view);
    Done();
  }
  void setVertexBuffers(uint32_t start, const plume::RenderVertexBufferView *views, uint32_t count,
                        const plume::RenderInputSlot *slots) override {
    uint8_t *p = Emit(kSetVertexBuffers, Size<VbHead>() + Size<plume::RenderVertexBufferView>(count) +
                                             (slots ? Size<plume::RenderInputSlot>(count) : 0));
    p = Put(p, VbHead{start, count, slots ? 1u : 0u});
    p = PutArray(p, views, count);
    if (slots)
      PutArray(p, slots, count);
    Done();
  }
  void setViewports(const plume::RenderViewport *v, uint32_t count) override {
    uint8_t *p = Emit(kSetViewports, Size<CountHead>() + Size<plume::RenderViewport>(count));
    PutArray(Put(p, CountHead{count}), v, count);
    Done();
  }
  void setScissors(const plume::RenderRect *r, uint32_t count) override {
    uint8_t *p = Emit(kSetScissors, Size<CountHead>() + Size<plume::RenderRect>(count));
    PutArray(Put(p, CountHead{count}), r, count);
    Done();
  }
  void setFramebuffer(const plume::RenderFramebuffer *fb) override { PutPtr(kSetFramebuffer, fb); }
  void setDepthBias(float a, float b, float c) override {
    Put(Emit(kSetDepthBias, Size<DepthBias>()), DepthBias{a, b, c});
    Done();
  }
  void setStencilReference(uint32_t reference) override {
    Put(Emit(kSetStencilReference, Size<CountHead>()), CountHead{reference});
    Done();
  }
  void clearColor(uint32_t attachment, plume::RenderColor color, const plume::RenderRect *rects,
                  uint32_t count) override {
    uint8_t *p = Emit(kClearColor, Size<ClearColorHead>() + Size<plume::RenderRect>(count));
    PutArray(Put(p, ClearColorHead{attachment, color, count}), rects, count);
    Done();
  }
  void clearDepthStencil(bool depth, bool stencil, float value, uint32_t stencil_value,
                         const plume::RenderRect *rects, uint32_t count) override {
    uint8_t *p = Emit(kClearDepthStencil, Size<ClearDepthHead>() + Size<plume::RenderRect>(count));
    PutArray(Put(p, ClearDepthHead{depth ? 1u : 0u, stencil ? 1u : 0u, value, stencil_value, count}), rects, count);
    Done();
  }
  void copyBufferRegion(plume::RenderBufferReference dst, plume::RenderBufferReference src, uint64_t size) override {
    Put(Emit(kCopyBufferRegion, Size<CopyBufferRegion>()), CopyBufferRegion{dst, src, size});
    Done();
  }
  void copyTextureRegion(const plume::RenderTextureCopyLocation &dst, const plume::RenderTextureCopyLocation &src,
                         uint32_t x, uint32_t y, uint32_t z, const plume::RenderBox *box) override {
    uint8_t *p = Emit(kCopyTextureRegion, Size<CopyTextureRegionHead>() + (box ? Size<plume::RenderBox>() : 0));
    p = Put(p, CopyTextureRegionHead{dst, src, x, y, z, box ? 1u : 0u});
    if (box)
      Put(p, *box);
    Done();
  }
  void copyBuffer(const plume::RenderBuffer *dst, const plume::RenderBuffer *src) override {
    Put(Emit(kCopyBuffer, Size<TwoPtr>()), TwoPtr{dst, src});
    Done();
  }
  void copyTexture(const plume::RenderTexture *dst, const plume::RenderTexture *src) override {
    Put(Emit(kCopyTexture, Size<TwoPtr>()), TwoPtr{dst, src});
    Done();
  }
  void resolveTexture(const plume::RenderTexture *dst, const plume::RenderTexture *src) override {
    Put(Emit(kResolveTexture, Size<TwoPtr>()), TwoPtr{dst, src});
    Done();
  }
  void resolveTextureRegion(const plume::RenderTexture *dst, uint32_t x, uint32_t y, const plume::RenderTexture *src,
                            const plume::RenderRect *rect, plume::RenderResolveMode mode) override {
    uint8_t *p = Emit(kResolveTextureRegion, Size<ResolveRegionHead>() + (rect ? Size<plume::RenderRect>() : 0));
    p = Put(p, ResolveRegionHead{dst, x, y, src, rect ? 1u : 0u, mode});
    if (rect)
      Put(p, *rect);
    Done();
  }
  void buildBottomLevelAS(const plume::RenderAccelerationStructure *, plume::RenderBufferReference,
                          const plume::RenderBottomLevelASBuildInfo &) override {
    Unsupported("acceleration structures");
  }
  void buildTopLevelAS(const plume::RenderAccelerationStructure *, plume::RenderBufferReference,
                       plume::RenderBufferReference, const plume::RenderTopLevelASBuildInfo &) override {
    Unsupported("acceleration structures");
  }
  void discardTexture(const plume::RenderTexture *texture) override { PutPtr(kDiscardTexture, texture); }
  void resetQueryPool(const plume::RenderQueryPool *pool, uint32_t first, uint32_t count) override {
    Put(Emit(kResetQueryPool, Size<QueryHead>()), QueryHead{pool, first, count});
    Done();
  }
  void writeTimestamp(const plume::RenderQueryPool *pool, uint32_t index) override {
    Put(Emit(kWriteTimestamp, Size<QueryHead>()), QueryHead{pool, index, 0});
    Done();
  }
  void BlendConstants(const float rgba[4]) {
    Floats4 f;
    std::memcpy(f.v, rgba, sizeof(f.v));
    Put(Emit(kBlendConstants, Size<Floats4>()), f);
    Done();
  }

private:
  Chunk *cur_ = nullptr;
  uint32_t commands_ = 0;

  void PutPtr(Op op, const void *ptr) {
    Put(Emit(op, Size<Ptr>()), Ptr{ptr});
    Done();
  }
  void Push(Op op, uint32_t range, const void *data, uint32_t offset, uint32_t size) {
    if (size == 0) {
      // plume reads the whole range then, whose size the proxy does not know: every caller gives it (package 28b).
      static bool logged = false;
      if (!logged) {
        logged = true;
        REXLOG_ERROR("[renut] record worker: push constants without a size (range {}); not recorded", range);
      }
      return;
    }
    uint8_t *p = Emit(op, Size<PushHead>() + Size<uint8_t>(size));
    PutArray(Put(p, PushHead{range, offset, size}), static_cast<const uint8_t *>(data), size);
    Done();
  }
  static void Unsupported(const char *what) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_ERROR("[renut] record worker: {} is not recorded (Renut's renderer does not use it)", what);
    }
  }
};

Recorder g_recorder;

}  // namespace

plume::RenderCommandList *Wrap(plume::RenderCommandList *real) {
  // Vulkan only: the blend constant is played as a Vulkan command (SetBlendConstant's own call).
  if (!real || !::renut::gpu::IsVulkan() || !On()) {
    g_direct_lists.fetch_add(1, std::memory_order_relaxed);
    return real;
  }
  {
    std::lock_guard lock(g_mutex);
    if (!g_started) {
      g_started = true;
      StartLongLivedThread(&Worker, 256u << 10);
    }
  }
  // Every earlier list was drained before its submit: the stream is empty here, so the target switches cleanly.
  g_recorder.real = real;
  g_lists.fetch_add(1, std::memory_order_relaxed);
  return &g_recorder;
}

void Drain() {
  if (g_started)
    g_recorder.Drain();
}

bool SetBlendConstants(plume::RenderCommandList *cmd, const float rgba[4]) {
  if (cmd != &g_recorder)
    return false;
  g_recorder.BlendConstants(rgba);
  return true;
}

bool IsProxy(const plume::RenderCommandList *cmd) {
  return cmd == &g_recorder;
}

void Shutdown() {
  if (!g_started)
    return;
  g_recorder.Drain();
  std::unique_lock lock(g_mutex);
  g_stop = true;
  g_work.notify_all();
  g_done.wait(lock, [] { return g_exited; });
}

std::atomic<uint64_t> g_probe_doubled{0};

int CostProbeDoubleDraws() {
  if (g_ab_off.load(std::memory_order_relaxed) != 20)
    return 0;
  const int kind = g_probe_kind.load(std::memory_order_relaxed);
  return kind >= 7 && kind <= 11 ? kind - 6 : 0;
}

std::atomic<uint64_t> g_probe_vertices{0};
std::mutex g_probe_vs_mutex;
std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> g_probe_vs;  // vertex shader -> draws, indices
// The doubled draws' geometry: the vertices in their index ranges, the draws that are strips, those with 32-bit indices.
std::atomic<uint64_t> g_probe_unique{0}, g_probe_strips{0}, g_probe_wide{0};
void CostProbeNoteDoubled(uint32_t vertices, uint64_t vs_hash, uint32_t unique, bool strip, bool wide) {
  g_probe_unique.fetch_add(unique, std::memory_order_relaxed);
  g_probe_strips.fetch_add(strip, std::memory_order_relaxed);
  g_probe_wide.fetch_add(wide, std::memory_order_relaxed);
  g_probe_doubled.fetch_add(1, std::memory_order_relaxed);
  g_probe_vertices.fetch_add(vertices, std::memory_order_relaxed);
  std::lock_guard lock(g_probe_vs_mutex);
  auto &e = g_probe_vs[vs_hash];
  ++e.first;
  e.second += vertices;
}

void LogBufferMemory(const plume::RenderBuffer *buffer, const char *name) {
  if (!buffer || !::renut::gpu::IsVulkan())
    return;
  static std::mutex mutex;
  static std::unordered_set<std::string> seen;
  std::lock_guard lock(mutex);
  if (!seen.insert(name).second)
    return;
  const auto *b = static_cast<const plume::VulkanBuffer *>(buffer);
  if (!b->device)
    return;
  const VkPhysicalDeviceMemoryProperties *props = nullptr;
  vmaGetMemoryProperties(b->device->allocator, &props);
  if (!props)
    return;
  const auto flags = [](VkMemoryPropertyFlags f) {
    std::string out;
    if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) out += " device-local";
    if (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) out += " host-visible";
    if (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) out += " host-coherent";
    if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) out += " host-cached";
    if (f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) out += " lazy";
    return out.empty() ? std::string(" none") : out;
  };
  if (seen.size() == 1) {
    for (uint32_t i = 0; i < props->memoryTypeCount; ++i)
      REXLOG_INFO("[memory] type {}: heap {} ({} MB),{}", i, props->memoryTypes[i].heapIndex,
                  props->memoryHeaps[props->memoryTypes[i].heapIndex].size >> 20, flags(props->memoryTypes[i].propertyFlags));
  }
  const uint32_t type = b->allocationInfo.memoryType;
  REXLOG_INFO("[memory] {}: type {},{}", name, type,
              type < props->memoryTypeCount ? flags(props->memoryTypes[type].propertyFlags) : std::string(" ?"));
}

void CostProbeNext() {
  // The cvar: 1-6 a bind kind (ProbeName), 7 they take turns, 8 depth-only draws (kind 7 here), 9 the same with
  // their first primitive only the second time (kind 8).
  static const int configured = REXCVAR_GET(renut_cost_probe);
  int kind = g_probe_kind.load(std::memory_order_relaxed);
  if (configured >= 1 && configured <= 6)
    kind = configured;
  else if (configured == 7)
    kind = kind % 6 + 1;
  else if (configured == 8)
    kind = 7;
  else if (configured == 9)
    kind = 8;
  else if (configured == 10)
    kind = kind == 7 ? 8 : 7;  // 8 and 9 in turn
  else if (configured == 11)
    kind = kind == 7 ? 9 : 7;  // whole draws and vertices only in turn
  else if (configured == 12)
    kind = kind >= 9 && kind < 11 ? kind + 1 : 9;  // vertices only, primitives only, each vertex once
  else
    kind = 0;
  g_probe_kind.store(kind, std::memory_order_relaxed);
  const uint64_t doubled = g_probe_doubled.exchange(0, std::memory_order_relaxed);
  const uint64_t vertices = g_probe_vertices.exchange(0, std::memory_order_relaxed);
  REXLOG_INFO("[probe] the next 10 s: {} played twice in the off half (draws drawn twice in the last 10 s: {}, "
              "{:.0f} indices or vertices each)",
              ProbeName(kind), doubled, doubled ? double(vertices) / double(doubled) : 0.0);
  const uint64_t unique = g_probe_unique.exchange(0, std::memory_order_relaxed);
  const uint64_t strips = g_probe_strips.exchange(0, std::memory_order_relaxed);
  const uint64_t wide = g_probe_wide.exchange(0, std::memory_order_relaxed);
  if (doubled)
    REXLOG_INFO("[probe] their geometry: {} indices, {} vertices in their ranges, {} strips of {} draws, {} with 32-bit "
                "indices", vertices, unique, strips, doubled, wide);
  std::vector<std::pair<uint64_t, std::pair<uint64_t, uint64_t>>> top;
  {
    std::lock_guard lock(g_probe_vs_mutex);
    top.assign(g_probe_vs.begin(), g_probe_vs.end());
    g_probe_vs.clear();
  }
  std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.second.second > b.second.second; });
  std::string line;
  for (size_t i = 0; i < top.size() && i < 8; ++i)
    line += fmt::format(" VS {:016X} {} draws {} indices;", top[i].first, top[i].second.first, top[i].second.second);
  if (!line.empty())
    REXLOG_INFO("[probe] doubled by vertex shader:{}", line);
}

void Report(int seconds) {
  (void)seconds;
  const uint64_t lists = g_lists.exchange(0, std::memory_order_relaxed);
  const uint64_t direct = g_direct_lists.exchange(0, std::memory_order_relaxed);
  if (!lists && !g_started)
    return;
  const uint64_t commands = g_commands.exchange(0, std::memory_order_relaxed);
  const uint64_t chunks = g_chunks.exchange(0, std::memory_order_relaxed);
  const uint64_t drains = g_drains.exchange(0, std::memory_order_relaxed);
  const uint64_t wait_us = g_drain_wait_us.exchange(0, std::memory_order_relaxed);
  const uint64_t busy_us = g_worker_busy_us.exchange(0, std::memory_order_relaxed);
  const uint64_t wakes = g_wakes.exchange(0, std::memory_order_relaxed);
  REXLOG_INFO("[renut] record worker (banjo_renut_record_worker): {} lists through it, {} direct; {} commands in {} "
              "chunks ({} wakes); worker playing {:.1f} ms; the render thread waited {:.1f} ms in {} drains",
              lists, direct, commands, chunks, wakes, double(busy_us) / 1000.0, double(wait_us) / 1000.0, drains);
  // Switch 2 (2026-12-14): by kind, per draw.
  {
    static const char *const kNames[kOpCount] = {
        "begin", "end", "barriers", "dispatch", "draw", "draw indexed", "pipeline", "compute layout", "compute push",
        "compute set", "graphics layout", "graphics push", "graphics set", "graphics set dynamic", "root descriptor",
        "index buffer", "vertex buffers", "viewports", "scissors", "framebuffer", "depth bias", "stencil reference",
        "clear color", "clear depth", "copy buffer region", "copy texture region", "copy buffer", "copy texture",
        "resolve", "resolve region", "discard", "reset queries", "timestamp", "blend constants",
        "graphics sets dynamic (merged)"};
    uint64_t c[kOpCount];
    for (int i = 0; i < kOpCount; ++i)
      c[i] = g_op_counts[i].exchange(0, std::memory_order_relaxed);
    const double draws = double(c[kDraw] + c[kDrawIndexed]);
    std::string line;
    for (int i = 0; i < kOpCount; ++i)
      if (c[i])
        line += fmt::format("{}{} {} ({:.2f}/draw)", line.empty() ? "" : ", ", kNames[i], c[i],
                            draws ? double(c[i]) / draws : 0.0);
    REXLOG_INFO("[renut] commands by kind: {}", line);
  }
}

}  // namespace banjo::renut_gpu::record
