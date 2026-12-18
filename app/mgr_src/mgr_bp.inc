// BP: the Pl0000 factory 822951E8 calls 822B4198, which writes vtable
// 82192A00. Slot +76 is 82AE13E8. Observe the original calls, never skip one.
REXCVAR_DEFINE_BOOL(mgr_player_probe, false, "MGR/Diagnostics",
                    "BP: time Pl0000, count skeleton passes and sample their outputs")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace bp {
bool Enabled() {
  static const bool enabled = REXCVAR_GET(mgr_player_probe);
  return enabled || mgr_bs::In(mgr_bs::Player);
}
struct Phase {
  uint64_t ns = 0, calls = 0, lists = 0, nodes = 0, samples = 0, identical = 0;
  void add(const Phase &p) {
    ns += p.ns; calls += p.calls; lists += p.lists; nodes += p.nodes;
    samples += p.samples; identical += p.identical;
  }
};
enum Part { First, Inside, Last, Middle, Action, Motion, State, Update, Transform, Filter, Query, Count };
constexpr const char *names[] = {"first", "inside", "last", "82A8AF08", "82AE02E0", "82D2DDF0", "82A81920", "82AAFC40", "82D19750", "82D19630", "82D18FB0"};
struct Pass {
  Phase parts[Count]{};
  uint32_t object = 0;
  int phase = First;
  bool sample = false;
  uint64_t total = 0, acquire = 0, held = 0, request = 0, taken = 0;
};
thread_local Pass *active = nullptr;
std::mutex mutex;
Pass totals, worst;
uint32_t calls = 0, frames = 0, sampled = 0;
std::atomic<uint32_t> serial{0};
// One sampling writer at most. Only read the root and nodes the original
// list is about to process. Compare matrices and quaternions, not padding.
// Equality of these outputs alone would not prove the call has no effects.
std::atomic_flag busy = ATOMIC_FLAG_INIT;
constexpr int capacity = 512;
uint8_t snapshot[capacity + 1][80];  // matrix +16..79, quaternion +96..111
bool Outputs(uint8_t *base, uint32_t root, uint32_t nodes, int count, bool save) {
  bool equal = true;
  for (int i = 0; i <= count; ++i) {
    const uint32_t addr = i ? nodes + (i - 1) * 176 : root;
    const auto *p = base + addr + rex::memory::detail::PhysicalHostOffset(addr);
    if (save) {
      std::memcpy(snapshot[i], p + 16, 64);
      std::memcpy(snapshot[i] + 64, p + 96, 16);
    } else if (std::memcmp(snapshot[i], p + 16, 64) || std::memcmp(snapshot[i] + 64, p + 96, 16)) {
      equal = false;
    }
  }
  return equal;
}
void List(PPCContext &ctx, uint8_t *base) {
  Pass &p = *active;
  Phase &a = p.parts[p.phase];
  const uint32_t list = ctx.r3.u32, root = ctx.r4.u32;
  const int count = int16_t(L32(base, list + 8) >> 16);
  const uint32_t nodes = L32(base, list);
  const bool check = p.sample && nodes && count > 0 && count <= capacity;
  ++a.lists;
  if (count > 0) a.nodes += count;
  if (check) Outputs(base, root, nodes, count, true);
  __imp__sub_82C370F8(ctx, base);
  if (check) {
    ++a.samples;
    a.identical += Outputs(base, root, nodes, count, false);
  }
}
void Record(Pass &p) {
  std::lock_guard lock(mutex);
  if (p.sample) ++sampled;
  else {
    ++calls;
    totals.total += p.total;
    totals.acquire += p.acquire;
    totals.held += p.held;
    if (p.total > worst.total) worst = p;
  }
  for (int i = 0; i < Count; ++i) {
    if (p.sample) {
      totals.parts[i].samples += p.parts[i].samples;
      totals.parts[i].identical += p.parts[i].identical;
    } else totals.parts[i].add(p.parts[i]);
  }
}
void Tick() {
  if (!Enabled()) return;
  static uint64_t last = NowNs();
  ++frames;
  const uint64_t now = NowNs();
  if (now - last < 10000000000ull) return;
  last = now;
  Pass sum, peak;
  uint32_t n, checks;
  {
    std::lock_guard lock(mutex);
    sum = totals; peak = worst; n = calls; checks = sampled;
    totals = {}; worst = {}; calls = sampled = 0;
  }
  REXLOG_INFO("[BP] Pl0000 {} frames, {} timed, {} sampled separately; mean {:.3f} ms, worst {:.3f} ms obj {:08X}; Havok acquire/hold mean {:.3f}/{:.3f} ms, on worst {:.3f}/{:.3f}",
              frames, n, checks, n ? sum.total / 1e6 / n : 0., peak.total / 1e6, peak.object,
              n ? sum.acquire / 1e6 / n : 0., n ? sum.held / 1e6 / n : 0., peak.acquire / 1e6, peak.held / 1e6);
  frames = 0;
  for (int i = 0; i < Count; ++i) {
    const Phase &a = sum.parts[i];
    REXLOG_INFO("[BP] {} inclusive {} calls, mean/player {:.3f} ms, on worst {:.3f} ms; {} lists {} nodes; unchanged outputs {}/{}",
                names[i], a.calls, n ? a.ns / 1e6 / n : 0., peak.parts[i].ns / 1e6,
                a.lists, a.nodes, a.identical, a.samples);
  }
}
} // namespace bp

// Single writer at a time: only the current owner can release the world.
static std::atomic<uint64_t> playerReleases{0};
extern "C" uint64_t MgrPlayerReleases() {
  return playerReleases.load(std::memory_order_relaxed);
}
extern "C" void MgrPlayerWorld(int phase) {
  auto *p = bp::active;
  if (!p) return;
  const uint64_t now = NowNs();
  if (phase == 0) p->request = now;
  else if (phase == 1) {
    p->acquire += now - p->request;
    p->taken = now;
  } else if (p->taken) {
    playerReleases.fetch_add(1, std::memory_order_relaxed);
    p->held += now - p->taken;
    p->taken = 0;
  }
}

REX_EXTERN(__imp__sub_82AE13E8);
REX_HOOK_RAW(sub_82AE13E8) {
  if (!bp::Enabled() || bp::active || L32(base, ctx.r3.u32) != 0x82192A00u) {
    __imp__sub_82AE13E8(ctx, base);
    return;
  }
  bp::Pass p;
  p.object = ctx.r3.u32;
  p.sample = (bp::serial.fetch_add(1, std::memory_order_relaxed) % 16 == 0) &&
             !bp::busy.test_and_set(std::memory_order_acquire);
  bp::active = &p;
  const uint64_t start = NowNs();
  __imp__sub_82AE13E8(ctx, base);
  p.total = NowNs() - start;
  bp::active = nullptr;
  if (p.sample) bp::busy.clear(std::memory_order_release);
  bp::Record(p);
}

REX_EXTERN(__imp__sub_82A8AF08);
REX_HOOK_RAW(sub_82A8AF08) {
  auto *p = bp::active;
  if (!p || ctx.r3.u32 != p->object) {
    __imp__sub_82A8AF08(ctx, base);
    return;
  }
  p->phase = bp::Inside;
  const uint64_t start = NowNs();
  __imp__sub_82A8AF08(ctx, base);
  p->parts[bp::Middle].ns += NowNs() - start;
  ++p->parts[bp::Middle].calls;
  p->phase = bp::Last;
}

#define MGR_BP_TIME(name, part)                        \
  REX_EXTERN(__imp__##name);                           \
  REX_HOOK_RAW(name) {                                 \
    auto *p = bp::active;                              \
    if (!p) { __imp__##name(ctx, base); return; }      \
    const uint64_t start = NowNs();                    \
    __imp__##name(ctx, base);                          \
    p->parts[bp::part].ns += NowNs() - start;          \
    ++p->parts[bp::part].calls;                        \
  }
MGR_BP_TIME(sub_82AE02E0, Action)
MGR_BP_TIME(sub_82D2DDF0, Motion)
MGR_BP_TIME(sub_82A81920, State)
MGR_BP_TIME(sub_82AAFC40, Update)
MGR_BP_TIME(sub_82D19750, Transform)
MGR_BP_TIME(sub_82D19630, Filter)
MGR_BP_TIME(sub_82D18FB0, Query)
#undef MGR_BP_TIME
