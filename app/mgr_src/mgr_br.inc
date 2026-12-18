// Included by mgr_job_report.cpp after the generated declarations.
#include "mgr_indirect.h"

REXCVAR_DEFINE_INT32(mgr_indirect_mode, 0, "MGR/Performance",
                     "0 original, 1 guarded direct calls, 2 alternating trial and sparse target census")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace mgr_br {
std::atomic<unsigned> mode{Original};

struct Slot {
  std::atomic<unsigned> pc{}, count{};
};
struct alignas(64) Histogram {
  Slot slots[256];
  std::atomic<unsigned> overflow{}, hits{};
};
static Histogram data[size];

// Multiple PPC workers. Slot keys never change, so late calls crossing a
// reporting boundary only move counts between adjacent windows.
void Record(unsigned index, unsigned target, bool hit) {
  constexpr auto relaxed = std::memory_order_relaxed;
  auto& h = data[index];
  if (hit) h.hits.fetch_add(1, relaxed);
  if (target) {
    const unsigned start = (target * 2654435761u) >> 24;
    for (unsigned i = 0; i < 16; ++i) {
      auto& slot = h.slots[(start + i) & 255];
      unsigned key = slot.pc.load(relaxed);
      if (!key && slot.pc.compare_exchange_strong(key, target, relaxed)) key = target;
      if (key == target) {
        slot.count.fetch_add(1, relaxed);
        return;
      }
    }
  }
  h.overflow.fetch_add(1, relaxed);
}

struct Arm { unsigned n, slow; double sum; };
static Arm arms[2]{};

static void ReportWindow() {
  for (unsigned i = 0; i < 2; ++i) {
    auto& a = arms[i];
    REXLOG_INFO("[BR] {} n={} work={:.4f}ms >20ms={}", i ? "direct" : "original",
                a.n, a.n ? a.sum / a.n : 0., a.slow);
    a = {};
  }
  for (auto c : callers) {
    for (unsigned s = 0; s < c.count; ++s) {
      auto& h = data[Index(c.pc, s)];
      unsigned overflow = h.overflow.exchange(0), total = overflow, top = 0, pc = 0;
      for (auto& slot : h.slots) {
        unsigned n = slot.count.exchange(0);
        total += n;
        if (n > top) {
          top = n;
          pc = slot.pc.load();
        }
      }
      unsigned hits = h.hits.exchange(0);
      if (total)
        REXLOG_INFO("[BR] {:08X}/{} sample={} top={:08X} n={} eligible={} overflow={}",
                    c.pc, s, total, pc, top, hits, overflow);
    }
  }
}

// Called at Swap with work time before pacing. 35 frames per cycle:
// census, two settling frames, then 4 blocks of 8 (ABBA, BAAB next cycle).
// Log after the last block so its cost falls outside timed frames.
static void Frame(double ms) {
  static const int setting = REXCVAR_GET(mgr_indirect_mode);
  if (!setting) return;
  if (setting == 1) {
    mode.store(Direct, std::memory_order_relaxed);
    return;
  }
  static unsigned phase = 35, cycles = 0;
  if (phase >= 3 && phase < 35 && ms > 0 && ms < 100) {
    auto& a = arms[mode.load(std::memory_order_relaxed)];
    ++a.n;
    a.sum += ms;
    a.slow += ms > 20.;
  }
  if (phase == 34 && ++cycles % 18 == 0) ReportWindow();
  phase = phase >= 34 ? 0 : phase + 1;
  const bool middle = phase >= 11 && phase < 27;
  mode.store(phase == 0 ? Sample : (middle != bool(cycles & 1) ? Direct : Original),
             std::memory_order_relaxed);
}
}  // namespace mgr_br
