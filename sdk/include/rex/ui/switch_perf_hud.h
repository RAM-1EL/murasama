/**
 * @file        rex/ui/switch_perf_hud.h
 *
 * @brief       Switch 2 port: the figures of the performance counter (L3 + R3), as Trishula's.
 *
 * The profiler thread (switch_perf.cpp) fills them once per second; the counter (overlay/perf_hud.cpp) reads them
 * on the UI thread.
 *
 * @license     BSD 3-Clause License
 */
#pragma once

#include <cstdint>

struct RexSwitchPerfHudData {
  float fps;            // guest presents over the last second
  float fps_average;    // over the last ten seconds
  uint32_t width;       // render resolution (Renut's latch)
  uint32_t height;
  uint32_t threads;     // live threads the profiler knows
  float cpu_total;      // % of one core, all threads together (600 = six cores full)
  uint32_t top_count;   // busiest threads, most first
  char top_name[4][24];
  float top_cpu[4];     // % of one core
};

extern "C" {
// false while the profiler has not measured a full second yet.
bool RexSwitchPerfHudRead(RexSwitchPerfHudData* out);
void RexSwitchPerfResolution(unsigned w, unsigned h);
}

namespace rex::ui {
// Toggled with L3 + R3 (switch_input_driver.cpp), on the UI thread.
void TogglePerfHud();
}  // namespace rex::ui
