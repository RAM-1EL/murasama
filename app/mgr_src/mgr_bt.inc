// Included in mgr_cut_steps.cpp. Only count outer creations actually
// reached from the cutting pass. Other factory users must not skew BT.
namespace bt {
using mgr_bt::Stats;
static int Mode() {
  static const int mode = REXCVAR_GET(mgr_cut_trial);
  return mode;
}
static std::atomic<bool> trial{};
static thread_local Stats* current = nullptr;
static thread_local unsigned step;
static std::mutex mutex;
static Stats frame;

struct Row {
  Stats s;
  unsigned id;
  int made, pending, deferred;
  double work, interval;
};

static void Tick(double work, int made, int pending, int deferred) {
  static Row rows[120];
  static unsigned used, id, episode, quiet;
  static bool active;
  static uint64_t last;
  const auto now = Now();
  Stats s;
  {
    std::lock_guard lock(mutex);
    s = frame;
    frame = {};
  }
  const double interval = last ? Ms(now - last) : 0.;
  last = now;
  ++id;
  if (s.accepted || s.held || s.calls || s.step21 || made || deferred) {
    active = true;
    quiet = 0;
  }
  if (!active) return;
  if (quiet < 7)
    rows[used++] = {s, id, made, pending, deferred, work, interval};
  const bool end = ++quiet > 30;
  if (used == 120 || end) {
    const char arm = trial.load(std::memory_order_relaxed) ? 'B' : 'A';
    for (unsigned i = 0; i < used; ++i) {
      const auto& r = rows[i];
      const auto& a = r.s;
      REXLOG_INFO("[BT] ep={} arm={} frame={} work={:.3f} interval={:.3f} cut={:.3f} create={:.3f} calls={} peak={:.3f} step={} batch={:.3f} batches={} largest={} s20={:.3f} s21={:.3f} accepted={} held={} made={} pending={} deferred={} oversized={} changed={}",
                  episode, arm, r.id, r.work, r.interval, Ms(a.cut), Ms(a.create), a.calls,
                  Ms(a.peak), a.peakStep, Ms(a.batch), a.batches, a.largest, Ms(a.step20),
                  Ms(a.step21), a.accepted, a.held, r.made, r.pending, r.deferred, a.oversized, a.changed);
    }
    used = 0;
  }
  if (end) {
    REXLOG_INFO("[BT] done={} arm={} frame={}", episode, trial.load() ? 'B' : 'A', id);
    active = false;
    ++episode;
    trial.store(Mode() == 2 && mgr_bt::Trial(episode), std::memory_order_relaxed);
  }
}
} // namespace bt
