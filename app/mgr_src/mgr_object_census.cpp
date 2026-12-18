// Diagnostic (--mgr_object_census=true): which game objects Blade Mode creates and how long they live.
//
// The game creates its objects by type id through sub_82BBCF70 (r4 = id): it looks the id up in the factory table
// with sub_82BBC128 (16-byte entries at 0x838ABAE0: id, factory, kind, name), calls the factory, then initialises the
// object (the failure path deletes it with sub_82BBC1D0, vtable[0] with r4 = 1, the generic delete). The hook below
// records each created object with its vtable; every 10 s the report names the types created in the interval, how
// many of each are still alive (their first word still holds the vtable they were created with) and how long the
// ones that went away had lived. A freed object whose memory still holds its vtable counts as alive until reused:
// the alive counts are an upper bound.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(mgr_object_census, false, "MGR/Diagnostics",
                    "Diagnostic: every 10 s, log the game object types created, alive and their lifetimes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

using Clock = std::chrono::steady_clock;

inline uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address + rex::memory::detail::PhysicalHostOffset(address), 4);
  return __builtin_bswap32(v);
}

std::string GuestString(const uint8_t* base, uint32_t address) {
  if (address < 0x82000000u || address >= 0x84000000u) return "?";
  std::string s;
  for (uint32_t i = 0; i < 48; ++i) {
    const char c = static_cast<char>(base[address + i + rex::memory::detail::PhysicalHostOffset(address + i)]);
    if (!c) break;
    s += c;
  }
  return s;
}

struct Live {
  uint32_t vtable;
  uint32_t id;
  Clock::time_point born;
};

struct TypeStats {
  std::string name;
  uint32_t created = 0;      // in the interval
  uint64_t created_all = 0;  // since boot
  uint32_t died = 0;         // in the interval
  double died_age_s = 0;     // sum of the ages of those
};

std::mutex g_mutex;
std::unordered_map<uint32_t, Live> g_live;  // object address -> record
std::unordered_map<uint32_t, TypeStats> g_types;
Clock::time_point g_last_report{};

}  // namespace

REX_EXTERN(__imp__sub_82BBCF70);
REX_HOOK_RAW(sub_82BBCF70) {
  if (!REXCVAR_GET(mgr_object_census)) {
    __imp__sub_82BBCF70(ctx, base);
    return;
  }
  const uint32_t id = ctx.r4.u32;
  __imp__sub_82BBCF70(ctx, base);
  const uint32_t object = ctx.r3.u32;
  if (!object) return;
  const uint32_t vtable = Load32(base, object);
  std::lock_guard lock(g_mutex);
  auto& t = g_types[id];
  if (t.name.empty()) {
    // The factory table entry: id, factory, kind, name.
    std::string name = "?";
    for (uint32_t e = 0x838ABAE0u; e < 0x838ABAE0u + 12736u; e += 16)
      if (Load32(base, e) == id) {
        name = GuestString(base, Load32(base, e + 12));
        break;
      }
    t.name = name;
  }
  ++t.created;
  ++t.created_all;
  g_live[object] = Live{vtable, id, Clock::now()};
}

// Called from the Swap hook (mgr_me_hooks.cpp), once a frame.
void MgrObjectCensusTick(const uint8_t* base) {
  if (!REXCVAR_GET(mgr_object_census)) return;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  if (g_last_report == Clock::time_point{}) g_last_report = now;
  if (now - g_last_report < std::chrono::seconds(10)) return;
  g_last_report = now;

  std::unordered_map<uint32_t, uint32_t> alive;
  for (auto it = g_live.begin(); it != g_live.end();) {
    if (Load32(base, it->first) != it->second.vtable) {
      auto& t = g_types[it->second.id];
      ++t.died;
      t.died_age_s += std::chrono::duration<double>(now - it->second.born).count();
      it = g_live.erase(it);
    } else {
      ++alive[it->second.id];
      ++it;
    }
  }

  struct Row {
    uint32_t id;
    const TypeStats* t;
    uint32_t alive;
  };
  std::vector<Row> rows;
  for (const auto& [id, t] : g_types)
    if (t.created || t.died || alive[id]) rows.push_back({id, &t, alive[id]});
  std::sort(rows.begin(), rows.end(),
            [](const Row& a, const Row& b) { return a.t->created + a.alive > b.t->created + b.alive; });
  std::string line;
  uint32_t total_alive = 0;
  for (const auto& [id, n] : alive) total_alive += n;
  for (size_t i = 0; i < rows.size() && i < 16; ++i) {
    const auto& r = rows[i];
    line += fmt::format(" {}({:05X}) +{} alive {}", r.t->name, r.id, r.t->created, r.alive);
    if (r.t->died) line += fmt::format(" gone {} after {:.1f}s", r.t->died, r.t->died_age_s / r.t->died);
    line += ";";
  }
  REXLOG_INFO("[census] 10 s: {} objects tracked alive;{}", total_alive, line);
  for (auto& [id, t] : g_types) {
    t.created = 0;
    t.died = 0;
    t.died_age_s = 0;
  }
}
