// Host harness for the BT scheduler, capture buffer and BS counter guards.
#include <cassert>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#define FMT_HEADER_ONLY
#include <fmt/format.h>
#include "mgr_bs.h"
#include "mgr_bt.h"

static int setting;
#define REXCVAR_GET(name) setting
#define REXLOG_INFO(format, ...) fmt::print(format "\n", __VA_ARGS__)
static uint64_t Now() { static uint64_t now; return now += 16667; }
static double Ms(uint64_t ticks) { return ticks / 1000.; }
#include "mgr_bt.inc"

int main(int argc, char**) {
  setting = argc > 1 ? 1 : 2;
  for (int spread = 0; spread <= 64; ++spread)
    for (int pending = 0; pending < 512; ++pending) {
      auto original = std::max(spread, pending / 6);
      assert(mgr_bt::Limit(spread, pending, false) == original);
      assert(mgr_bt::Limit(spread, pending, true) ==
             (pending == 0 && spread == 4 ? 2 : original));
    }
  assert(mgr_bs::CpuDelta(30, 50) == 20);
  assert(!mgr_bs::CpuDelta(0, 50) && !mgr_bs::CpuDelta(50, 0) && !mgr_bs::CpuDelta(50, 49));
  std::vector<std::thread> writers;
  for (int i = 0; i < 8; ++i)
    writers.emplace_back([] { for (int j = 0; j < 1000; ++j) mgr_bs::CountCopy(j % 2 ? 64 : 128); });
  for (auto& t : writers) t.join();
  uint64_t bytes = 0, calls = 0, small = 0;
  for (auto& c : mgr_bs::counts) { bytes += c.bytes; calls += c.copies; small += c.small; }
  assert(bytes == 768000 && calls == 8000 && small == 4000);

  bt::Tick(10, 0, 0, 0);
  for (int i = 0; i < 8; ++i) {
    const bool b = setting == 2 && (i % 4 == 1 || i % 4 == 2);
    assert(bt::trial == b);
    for (int j = 0; j < (i == 7 ? 241 : 1); ++j) {
      mgr_bt::Stats s;
      s.Created(1100, 21);
      s.Created(1300, 21);
      s.EndStep(2700, 0, 0, 21);
      s.Created(400, 20);
      s.EndStep(500, 2400, 2, 20);
      s.cut = 3400;
      s.accepted = 1;
      s.changed = s.held = b;
      bt::frame.Add(s);
      assert(bt::frame.peak == 1300 && bt::frame.peakStep == 21 && bt::frame.calls == 3);
      assert(bt::frame.batch == 2400 && bt::frame.largest == 2 && bt::frame.batches == 2);
      bt::Tick(21., 2, 0, b ? 2 : 0);
    }
    for (int k = 0; k < 30; ++k) {
      assert(bt::trial == b);
      bt::Tick(12., 0, k == 0 && b ? 2 : 0, 0);
    }
  }
}
