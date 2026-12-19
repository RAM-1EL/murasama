// Switch 2 port (MGR_DRAKO3D with MGR_SD_SHADERS): the game shaders' GLSL for drako3d, made on the console.
//
// tools/deko3d_glsl.py's convert() for the game shaders (sampler words in handle form, no push-bound textures), in C++:
// SPIRV-Cross's Vulkan GLSL of a shader -> the GLSL uam2rt compiles, with the "// banjo-dk" line the back end reads.
// Its input there is DXC's SPIR-V; here glslang's (shaderkit), whose SPIRV-Cross text differs in one way that matters:
// the constant buffers' instances are named g_UboX_1 (their block types take g_UboX), so NormalizeGlslangNames() gives
// them DXC's form first. Checked on the PC against the Python tools for all 1202 shaders of MGR (shaderkit_host).
//
// Only what MGR's game shaders use is carried over; what they never have (push constants, storage buffers, a constant
// buffer component chosen at run time) is refused with a message instead of guessed at.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace shaderkit::deko3d {

// SPIRV-Cross's Vulkan GLSL 460 of the shader (deko3d_spirv.cpp). False with the reason on failure.
bool VulkanGlsl(std::vector<uint32_t> spirv, std::string &out, std::string &error);

// g_UboX_1 -> g_UboX, and the block type g_UboX -> type_g_UboX.
std::string NormalizeGlslangNames(const std::string &text);

// tools/deko3d_glsl.py convert(src, stage, DEFAULT_UBO_MAP, 'handle'). False with the reason when unsupported.
bool Convert(const std::string &src, bool vertex, std::string &out, std::string &error);

}  // namespace shaderkit::deko3d
