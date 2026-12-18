// banjo-nx - lets the masseffect-nx renderer (written for aarch64: the Switch and an Apple Silicon Mac) build on an
// x86-64 Windows PC, for debugging the renderer on PC before the console.
//   - NEON: the real intrinsics on aarch64; SIMDe's portable implementation (SDK thirdparty) elsewhere, with the
//     same names, so the vectorised paths run unchanged (slower, but identical results).
//   - Switch thread helpers from sdk/src/core/threading_switch.h and the profiler counters: no-ops off the Switch.
#pragma once

#include <rex/platform.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#else
#ifndef SIMDE_ENABLE_NATIVE_ALIASES
#define SIMDE_ENABLE_NATIVE_ALIASES
#endif
#include <simde/arm/neon.h>
#endif

#if REX_PLATFORM_SWITCH
#include <threading_switch.h>
#include <switch.h>
// Restore the calling thread's affinity to the cores Horizon actually allows.
inline bool RexSwitchUnpinCurrentThread(int preferred) {
  u64 allowed = 0;
  if (R_FAILED(svcGetInfo(&allowed, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0))) return false;
#if !defined(__SWITCH2__)
  allowed &= 0x7;  // the Switch 1's three cores (Switch 2: all the process's, 2026-12-14)
#endif
  if (!allowed) return false;
  if (preferred < 0 || preferred >= 64 || !(allowed & (u64(1) << preferred)))
    preferred = __builtin_ctzll(allowed);
  return RexSwitchSetCurrentThreadMask(preferred, allowed);
}
#else
inline bool RexSwitchSetCurrentThreadPriorityOk(int) { return true; }
inline int RexSwitchCurrentCore() { return -1; }
inline bool RexSwitchSetCurrentThreadCore(int) { return true; }
#endif
