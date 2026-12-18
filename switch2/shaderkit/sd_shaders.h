// Switch 2 port (MGR_SD_SHADERS): the renderer's shader cache read from the SD card, next to the NRO
// (cache/mgr_shaders.bin), and built there from the player's own data000.cpk at the first start (shaderkit.h). The NRO
// then holds no translated game shader.
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace mgr::sd_shaders {

// Before the renderer starts (the pipeline prebuild reads the shader table as it starts): where the game is, and the
// cache file loaded if it is there and was made from this data000.cpk by this format.
void Init(const std::string &game_root);

// The shader table is loaded.
bool Ready();

// renut_pipelines.bin's key (banjo_renut_tuning.cpp), known before the shaders are: the file format and the CPK.
std::string PipelineTag();

// Builds the file and loads it; progress(stage, done, total) from the building threads (shaderkit::Stage). Before the
// guest starts: nothing reads the shader table meanwhile.
bool Build(const std::function<void(int, size_t, size_t)> &progress, std::string &error);

}  // namespace mgr::sd_shaders
