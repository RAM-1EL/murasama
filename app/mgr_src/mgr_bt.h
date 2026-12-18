#pragma once
#include <algorithm>
#include <cstdint>

namespace mgr_bt {
// One arm per burst, ABBA. Never tighten a non-default configuration or
// reduce the catch-up budget after a pass deferred work.
inline bool Trial(unsigned episode) { return ((episode + 1) & 2) != 0; }
inline int Limit(int spread, int pending, bool trial) {
  return trial && spread == 4 && pending == 0 ? 2 : std::max(spread, pending / 6);
}
struct Stats {
  uint64_t cut{}, create{}, peak{}, batch{}, step20{}, step21{};
  unsigned calls{}, batches{}, largest{}, peakStep{}, accepted{}, held{}, oversized{}, changed{};
  void Add(const Stats& s) {
    cut += s.cut;
    create += s.create;
    if (s.peak > peak) { peak = s.peak; peakStep = s.peakStep; }
    batch = std::max(batch, s.batch);
    largest = std::max(largest, s.largest);
    step20 += s.step20;
    step21 += s.step21;
    calls += s.calls;
    batches += s.batches;
    accepted += s.accepted;
    held += s.held;
    oversized += s.oversized;
    changed += s.changed;
  }
  void Created(uint64_t dt, unsigned step) {
    ++calls;
    create += dt;
    if (dt > peak) { peak = dt; peakStep = step; }
  }
  void EndStep(uint64_t elapsed, uint64_t priorTicks, unsigned priorCalls, unsigned step) {
    if (step == 20) step20 += elapsed;
    if (step == 21) step21 += elapsed;
    if (calls == priorCalls) return;
    ++batches;
    batch = std::max(batch, create - priorTicks);
    largest = std::max(largest, calls - priorCalls);
  }
};
}
