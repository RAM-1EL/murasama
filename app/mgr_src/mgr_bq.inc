// Bias from a changing fight is reduced by swapping the order every pair.
// Bucket the completed physics dispatches by actual lock traffic. The job
// duration is wall time, acquisition and worker CPU are sums across threads.
struct BqBucket {
  Job job;
  double work = 0;
  uint32_t frames = 0, slow = 0;
  void add(const Job &j, double ms) {
    job.Add(j);
    work += ms;
    ++frames;
    slow += ms > 20;
  }
};
void BqTick(double work, bool flush) {
  static BqBucket stats[2][3];
  static unsigned index = 0;
  constexpr unsigned arms[] = {1, 2, 2, 1};
  bqArm.store(arms[++index % 4], std::memory_order_relaxed);
  for (const Job &j : g_frame) {
    const auto &p = j.probe;
    if (j.function != kPhysics || j.forks != 1 || !p.locks || work >= 100 || p.arm < 1 || p.arm > 2)
      continue;
    stats[p.arm - 1][p.locks < 36 ? 0 : p.locks < 48 ? 1 : 2].add(j, work);
  }
  if (!flush) return;
  for (int a = 0; a < 2; ++a) {
    for (int load = 0; load < 3; ++load) {
      auto &b = stats[a][load];
      if (!b.frames) continue;
      const double n = b.frames;
      const auto &j = b.job;
      const auto &p = j.probe;
      REXLOG_INFO("[BQ] {} locks {}: {} frames, work {:.3f} ms, {} over 20; physics wall {:.3f} leader wait {:.3f} worker CPU sum {:.3f} acquire sum {:.3f} hold sum {:.3f} ms/frame; totals {} locks {} extended {} park attempts, acquisitions spanning releases: player {} physics {}",
                  a ? "32us" : "base", load == 0 ? "<36" : load == 1 ? "36-47" : "48+",
                  b.frames, b.work / n, b.slow, Ms(j.wall) / n, Ms(j.wait) / n, Ms(j.cpu) / n,
                  Ms(p.acquire) / n, Ms(p.hold) / n, p.locks, p.extended, p.parks, p.playerOverlap, p.physicsOverlap);
      b = {};
    }
  }
}
