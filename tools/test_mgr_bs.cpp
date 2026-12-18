// Host-only harness. See PROFILING.md for invocation.
#include <algorithm>
#include <cassert>
#include <thread>
#include <vector>
#define FMT_HEADER_ONLY
#include <fmt/format.h>
#include "mgr_bs.h"

#define __SWITCH2__
#define REX_EXTERN(fn) void fn(int&, int*)
struct Setting {
  Setting range(int, int) { return {}; }
  Setting lifecycle(int) { return {}; }
};
namespace rex::cvar { struct Lifecycle { enum { kInitOnly }; }; }
#define REXCVAR_DEFINE_INT32(name, ...) Setting name = Setting{}
#define REXCVAR_DEFINE_BOOL(name, ...) Setting name = Setting{}
#define REXCVAR_GET(name) 1
#define REXLOG_INFO(format, ...) fmt::print(format "\n", __VA_ARGS__)
double Ms(uint64_t ticks) { return ticks / 1000.; }
#include "mgr_br.inc"
#include "mgr_bs.inc"

int main() {
  using namespace mgr_bs;
  assert(Enabled() && In(Off));
  static_assert(mgr_br::size == 314);
  std::vector<std::thread> writers;
  for (int i = 0; i < 4; ++i)
    writers.emplace_back([] {
      for (unsigned j = 0; j < 10000; ++j) mgr_br::Record(1, 1 + j % 400, false);
    });
  for (auto& t : writers) t.join();
  auto& h = mgr_br::data[1];
  unsigned total = h.overflow;
  assert(total > 0);
  for (auto& s : h.slots) total += s.count;
  assert(total == 40000);
  uint64_t now = 1;
  Frame({}, now);
  for (unsigned cycle = 0; cycle < 12; ++cycle) {
    unsigned seen = 0;
    for (unsigned b = 0; b < 7; ++b) {
      unsigned p = phase.load();
      seen |= 1u << p;
      unsigned samples = 0;
      for (unsigned i = 0; i < length; ++i) {
        assert(pos == i && phase == p);
        if (mgr_br::mode == mgr_br::Wide) {
          assert(p == Dispatches && i >= 2);
          mgr_br::Record(0, 0x822A5F08, true);
          ++samples;
        }
        Row r{};
        r.work = i == 3 ? 150 : i == 119 ? 21 : 12;
        now += 16667;
        Frame(r, now);
      }
      assert(p == Dispatches ? samples >= 10 && samples <= 11 : samples == 0);
    }
    assert(seen == 0xfe);
  }
  assert(window == 84);
}
