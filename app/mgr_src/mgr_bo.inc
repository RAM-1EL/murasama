// Included by mgr_job_report.cpp. One writer per dispatch, merged after the
// worker's completion signal. No allocation, logging or lock inside a probe.
bool BqOn() {
  static const bool enabled = REXCVAR_GET(mgr_world_ab);
  return enabled;
}
std::atomic<uint32_t> bqArm{1}; // 1 control, 2 extended spin, 3 mixed (discard)
bool BoOn() {
  static const bool enabled = REXCVAR_GET(mgr_cpu_probe);
  return enabled || BqOn();
}

constexpr uint32_t kPhysics = 0x82D2EEC0, kObjects = 0x82BBFCE8;
struct Probe {
  uint64_t acquire = 0, hold = 0, peak = 0, longest = 0, methods = 0;
  uint32_t locks = 0, calls = 0, target = 0, object = 0, table = 0, offset = 0;
  uint32_t arm = 0, playerOverlap = 0, physicsOverlap = 0, parks = 0, extended = 0;
  void Merge(const Probe &p) {
    arm |= p.arm;
    playerOverlap += p.playerOverlap;
    physicsOverlap += p.physicsOverlap;
    parks += p.parks;
    extended += p.extended;
    locks += p.locks;
    acquire += p.acquire;
    hold += p.hold;
    peak = std::max(peak, p.peak);
    calls += p.calls;
    methods += p.methods;
    if (p.longest > longest) {
      longest = p.longest;
      target = p.target;
      object = p.object;
      table = p.table;
      offset = p.offset;
    }
  }
};
thread_local Probe *t_physics = nullptr;
thread_local uint64_t t_request = 0, t_taken = 0;

// The SDK calls these only for the world's guest critical section. Time
// outer acquisitions including the fast path, not just sleeps. Exclude
// nested enters and stop the hold clock before waking a waiter.
extern "C" void MgrPlayerWorld(int phase);
extern "C" uint64_t MgrPlayerReleases();
std::atomic<uint64_t> physicsReleases{0};
thread_local uint64_t playerAtRequest = 0, physicsAtRequest = 0;

// Called once after the ordinary spin failed, before the SDK parks.
// Return an absolute deadline measured from the original request.
extern "C" uint64_t MgrWorldDeadline() {
#if defined(__SWITCH__)
  if (t_physics && t_physics->arm == 2) {
    const auto deadline = t_request + uint64_t(armGetSystemTickFreq()) * 32 / 1000000;
    if (Now() < deadline) {
      ++t_physics->extended;
      return deadline;
    }
  }
#endif
  return 0;
}
extern "C" void MgrWorldProbe(int phase) {
  if (phase == 3) {
    if (t_physics) ++t_physics->parks;
    return;
  }
  MgrPlayerWorld(phase);
  Probe *p = t_physics;
  if (!p) return;
  const uint64_t now = Now();
  if (phase == 0) {
    t_request = now;
    if (p->arm) {
      playerAtRequest = MgrPlayerReleases();
      physicsAtRequest = physicsReleases.load(std::memory_order_relaxed);
    }
  } else if (phase == 1) {
    if (p->arm) {
      p->playerOverlap += playerAtRequest != MgrPlayerReleases();
      p->physicsOverlap += physicsAtRequest != physicsReleases.load(std::memory_order_relaxed);
    }
    const uint64_t elapsed = now - t_request;
    p->acquire += elapsed;
    p->peak = std::max(p->peak, elapsed);
    ++p->locks;
    t_taken = now;
  } else if (t_taken) {
    if (p->arm) physicsReleases.fetch_add(1, std::memory_order_relaxed);
    p->hold += now - t_taken;
    t_taken = 0;
  }
}

// Mirror sub_82BBFCE8 only under BO. Same queue, filters, guest stack
// and virtual targets. Capture identity before the call can free the object.
void ObjectPass(PPCContext &ctx, uint8_t *base, Probe &p) {
  const uint32_t stack = ctx.r1.u32;
  ctx.r1.u32 = stack - 112;
  REX_STORE_U32(ctx.r1.u32, stack);
  const uint64_t queue = ctx.r4.u64;
  for (;;) {
    ctx.r3.u64 = queue;
    __imp__sub_82BBE880(ctx, base);
    const uint32_t obj = ctx.r3.u32;
    if (!obj) break;
    if (REX_LOAD_U32(obj + 1404) || (REX_LOAD_U32(REX_LOAD_U32(obj + 1248) + 40) & 3))
      continue;
    auto invoke = [&](uint32_t slot) {
      const uint32_t table = REX_LOAD_U32(obj);
      const uint32_t method = REX_LOAD_U32(table + slot);
      ctx.r3.u64 = obj;
      ctx.r11.u64 = table;
      ctx.r10.u64 = method;
      const uint64_t begin = Now();
      REX_CALL_INDIRECT_FUNC(method);
      const uint64_t elapsed = Now() - begin;
      ++p.calls;
      p.methods += elapsed;
      if (elapsed > p.longest) {
        p.longest = elapsed;
        p.object = obj;
        p.table = table;
        p.target = method;
        p.offset = slot;
      }
    };
    invoke(172);
    if (ctx.r3.u32 && !(REX_LOAD_U32(obj + 1200) & 4))
      invoke(REX_LOAD_U32(obj + 1376) ? 260 : 76);
  }
  ctx.r1.u32 = stack;
}

void Dispatch(PPCContext &ctx, uint8_t *base, uint32_t fn, Probe &p) {
  if (fn == kObjects && (BoOn() || mgr_bs::In(mgr_bs::Physics))) {
    ObjectPass(ctx, base, p);
  } else if (fn == kPhysics && (BoOn() || mgr_bs::In(mgr_bs::Physics))) {
    Probe *outer = t_physics;
    const auto request = t_request, taken = t_taken;
    if (BqOn()) p.arm = bqArm.load(std::memory_order_relaxed);
    t_physics = &p;
    t_taken = 0;
    REX_CALL_INDIRECT_FUNC(fn);
    t_physics = outer;
    t_request = request;
    t_taken = taken;
  } else {
    REX_CALL_INDIRECT_FUNC(fn);
  }
}
