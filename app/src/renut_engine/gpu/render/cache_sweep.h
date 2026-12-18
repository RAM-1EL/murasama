/**
 * @file    gpu/render/cache_sweep.h
 * @brief   Switch 2 (2026-12-16, renut_stream_sweep_spread): a node map's expired entries erased a slice a frame.
 *
 * The stream and index caches were swept whole every 60 frames. MGR draws from many addresses it never uses again, so
 * they held 158,000 entries, and reading them all held the render thread 20-42 ms: a freeze of two or three frames every
 * second (mgr_118). Here each call reads 1/kSweepFrames of the buckets: every entry is still looked at once in that many
 * frames. A rehash only moves entries between buckets: one may be looked at late or twice, which does no harm.
 */
#pragma once

#include <cstddef>

namespace renut::gpu {

constexpr size_t kSweepFrames = 60;

// 'expired(entry)': whether it goes. 'erased(entry)': called right before it is erased.
template <typename Map, typename Expired, typename Erased>
void SweepSlice(Map &map, size_t &cursor, Expired &&expired, Erased &&erased) {
  const size_t buckets = map.bucket_count();
  if (map.empty() || !buckets)
    return;
  for (size_t n = (buckets + kSweepFrames - 1) / kSweepFrames; n; --n) {
    if (cursor >= buckets)
      cursor = 0;
    // An erase ends the bucket's iteration (its iterators are local ones): the bucket is read again from its start.
    for (bool again = true; again;) {
      again = false;
      for (auto it = map.begin(cursor); it != map.end(cursor); ++it) {
        if (!expired(*it))
          continue;
        erased(*it);
        map.erase(map.find(it->first));
        again = true;
        break;
      }
    }
    ++cursor;
  }
}

}  // namespace renut::gpu
