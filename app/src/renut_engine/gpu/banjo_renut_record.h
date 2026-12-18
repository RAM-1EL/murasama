// banjo-nx (package 28b): banjo_renut_record_worker, Renut's renderer's command recording split across two threads.
//
// On the console the render thread was the limit (about 38 ms a frame at 1020 MHz), and a quarter of it was inside
// plume and NVK recording the Vulkan commands. While a command list is open the render thread now records into a
// proxy (the same plume::RenderCommandList calls, each one copied into a chunk of a command stream, its arrays with
// it), and a worker thread on another core plays the chunks on the real command list in the same order. Before the
// list is ended and submitted the render thread waits until the worker has played everything (Drain). The GPU gets
// the same commands in the same order, so the image is the same; what moves to the worker is the driver's work.
// banjo-nx's own renderer does the same (its deferred recording, -10-12 % a draw on the console in package 24b).
#pragma once

#include <cstdint>

namespace plume {
struct RenderBuffer;
struct RenderCommandList;
}

namespace banjo::renut_gpu::record {

// Render thread, when a list is opened (Video::EnsureCommandListLocked): the list to record into, the proxy over
// 'real' when banjo_renut_record_worker is on (and in-run A/B target 14 not in its off half), else 'real'.
plume::RenderCommandList *Wrap(plume::RenderCommandList *real);
// Render thread: every command recorded so far played on the real list (before it is ended and submitted).
void Drain();
// SetBlendConstant (backend.cpp) calls Vulkan on the real command buffer itself: on the proxy it is a command too.
// True when 'cmd' is the proxy (the constant is then recorded).
bool SetBlendConstants(plume::RenderCommandList *cmd, const float rgba[4]);
// True when 'cmd' is the proxy: banjo_renut_tuning's NVK prefetch hint is then given by the worker before it binds.
bool IsProxy(const plume::RenderCommandList *cmd);
void Shutdown();
void Report(int seconds);  // the "[renut] record worker" line

// Switch 2 (2026-12-16, renut_cost_probe): what one more command of a kind costs NVK. With banjo_renut_ab_target = 20,
// the A/B's off half plays the probed kind's commands twice (the same command again: same output); the [renut A/B]
// line's GPU and render thread difference over the commands of that kind a frame is its cost. Called after each
// [renut A/B] line: with renut_cost_probe = 7 the kinds take turns.
void CostProbeNext();
// 8: depth-only draws drawn twice (render/draw.cpp), 9: again with their first primitive only, 11: whole again or
// under an empty scissor (vertices only) in turn. In the off half while one of them is probed: 1 (whole draw),
// 2 (first primitive) or 3 (empty scissor); else 0. 12, all under an empty scissor, in turn: 3, then 4 (every index 0:
// one vertex shaded, so the index and primitive work alone), then 5 (not indexed: each vertex of the range once, so the
// vertex work without the index buffer or any vertex shaded twice).
int CostProbeDoubleDraws();
void CostProbeNoteDoubled(uint32_t vertices, uint64_t vs_hash, uint32_t unique, bool strip, bool wide);
// Switch 2 (2026-12-16): once per name, the Vulkan memory type a buffer was given (and, the first time, every
// memory type of the device), for the vertex work study: is the geometry in memory the GPU reads through its cache?
void LogBufferMemory(const plume::RenderBuffer *buffer, const char *name);
}  // namespace banjo::renut_gpu::record
