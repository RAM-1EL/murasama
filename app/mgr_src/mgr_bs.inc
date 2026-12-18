// One writer at NoteRelease. Jobs come from the same mutex-protected Swap
// snapshot as [jobs]. Never switch a worker's entry point mid-session.
REXCVAR_DEFINE_BOOL(mgr_deep_profile, false, "MGR/Diagnostics",
                    "BS rotating profile, including job timings and GPU queries")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace mgr_bs {
static bool Enabled() {
  static const bool on = REXCVAR_GET(mgr_deep_profile);
  return on;
}
constexpr unsigned length = 120;
static constexpr const char* names[] = {"off","base","physics","player","indirect","gpu","memory","cuts"};
struct Row {
  double work{}, interval{}, physics{}, objects{}, wait{}, workerCpu{}, lock{}, method{}, cut{}, create{};
  unsigned target{};
  bool sample{};
};
static Row rows[length];
static unsigned pos, window;
static uint64_t previous;

static void Targets() {
  // At most once per cycle. Keep totals even if the bounded hash table fills.
  unsigned i = 0;
  for (auto c : mgr_br::callers) {
    for (unsigned s = 0; s < c.count; ++s) {
      auto& h = mgr_br::data[i++];
      unsigned lost = h.overflow.exchange(0), total = lost, best = 0, target = 0;
      for (auto& slot : h.slots) {
        if (!slot.count.load(std::memory_order_relaxed)) continue;
        unsigned n = slot.count.exchange(0);
        total += n;
        if (n > best) { best = n; target = slot.pc.load(); }
      }
      h.hits.exchange(0);
      if (total)
        REXLOG_INFO("[BS] site={:08X}/{} total={} top={:08X} hits={} lost={}",
                    c.pc, s, total, target, best, lost);
    }
  }
}

static void Finish(unsigned p) {
  unsigned n = 0, slow = 0, late = 0, gaps = 0, sampled = 0, worst = 0;
  double sum = 0, peak = 0, wait = 0, cpu = 0, phys = 0, obj = 0, locks = 0;
  double times[length];
  // Two settling frames absorb asynchronous work and the previous report.
  for (unsigned i = 2; i < length; ++i) {
    const auto& r = rows[i];
    if (r.sample) { ++sampled; continue; }
    if (!(r.work > 0 && r.work < 100 && r.interval > 0 && r.interval < 100)) { ++gaps; continue; }
    times[n++] = r.work;
    sum += r.work;
    slow += r.work > 20;
    late += r.work > 1000. / 60.;
    wait += r.wait;
    cpu += r.workerCpu;
    phys += r.physics;
    obj += r.objects;
    locks += r.lock;
    if (r.work > peak) { worst = i; peak = r.work; }
  }
  std::sort(times, times + n);
  const double d = std::max(n, 1u);
  REXLOG_INFO("[BS] block={} phase={} n={} gaps={} samples={} avg={:.3f} p95={:.3f} max={:.3f} late={} slow={} wait={:.3f} workerCpu={:.3f} physics={:.3f} objects={:.3f} lock={:.3f}",
              window, names[p], n, gaps, sampled, sum/d, n ? times[(95*n-1)/100] : 0.,
              peak, late, slow, wait/d, cpu/d, phys/d, obj/d, locks/d);
  if (slow) {
    for (unsigned i = worst - 2; i <= worst + 2 && i < length; ++i) {
      const auto& r = rows[i];
      REXLOG_INFO("[BS] frame={} delta={} work={:.3f} interval={:.3f} physics={:.3f} objects={:.3f} wait={:.3f} lock={:.3f} method={:08X}/{:.3f} cut={:.3f} create={:.3f} sampled={}",
                  window * length + i, int(i)-int(worst), r.work, r.interval, r.physics, r.objects,
                  r.wait, r.lock, r.target, r.method, r.cut, r.create, unsigned(r.sample));
    }
  }
  if (p == Dispatches) Targets();
  if (p == Memory) {
    uint64_t copies = 0, bytes = 0, small = 0;
    for (auto& c : counts) {
      copies += c.copies.exchange(0);
      bytes += c.bytes.exchange(0);
      small += c.small.exchange(0);
    }
    REXLOG_INFO("[BS] memcpy={} bytes={} small={}", copies, bytes, small);
  }
  if (p == Cuts) REXLOG_INFO("[BS] creates={}", creates.exchange(0));
}

static void Frame(Row r, uint64_t now) {
  unsigned p = phase.load(std::memory_order_relaxed);
  if (p != Off) {
    r.interval = Ms(now - previous);
    r.sample = mgr_br::mode.load(std::memory_order_relaxed) == mgr_br::Wide;
    r.cut = Ms(cutTicks.exchange(0));
    r.create = Ms(createTicks.exchange(0));
    rows[pos++] = r;
    if (pos == length) {
      Finish(p);
      ++window;
      pos = 0;
    }
  }
  previous = now;
  if (!pos) {
    // All seven phases once per cycle. Vary order and sampling offset.
    const unsigned cycle = window / 7, step = 1 + cycle % 6;
    p = 1 + ((window % 7) * step + cycle * 3) % 7;
    phase.store(p, std::memory_order_relaxed);
  }
  const bool sample = p == Dispatches && pos >= 2 && (pos + window / 7) % 11 == 0;
  mgr_br::mode.store(sample ? mgr_br::Wide : mgr_br::Original, std::memory_order_relaxed);
}
} // namespace mgr_bs
