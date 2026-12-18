#pragma once
#include <atomic>
#include <cstdint>

namespace mgr_bs {
enum Phase : unsigned { Off, Base, Physics, Player, Dispatches, Gpu, Memory, Cuts };
inline std::atomic<unsigned> phase{Off};
inline bool In(Phase p) { return phase.load(std::memory_order_relaxed) == p; }
// Producers may cross a Swap. These are aggregate observations only.
inline std::atomic<uint64_t> cutTicks{}, createTicks{}, creates{};
// Keep unrelated copy workers off each other's cache lines. Reuse slots
// safely if more than 128 distinct threads reach the memory phase.
struct alignas(128) CopyCounts {
  std::atomic<uint64_t> bytes{}, copies{}, small{};
};
inline CopyCounts counts[128];
inline void CountCopy(unsigned n) {
  static std::atomic<unsigned> next{};
  static thread_local const unsigned index = next.fetch_add(1, std::memory_order_relaxed) % 128;
  auto& c = counts[index];
  c.bytes.fetch_add(n, std::memory_order_relaxed);
  c.copies.fetch_add(1, std::memory_order_relaxed);
  if (n <= 64) c.small.fetch_add(1, std::memory_order_relaxed);
}
inline uint64_t CpuDelta(uint64_t begin, uint64_t end) {
  return begin && end >= begin ? end - begin : 0;
}
}
