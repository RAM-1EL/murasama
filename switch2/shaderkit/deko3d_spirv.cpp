// Switch 2 port: SPIRV-Cross's Vulkan GLSL of a shader, as `spirv-cross x.spv --version 460 --vulkan-semantics
// --relax-nan-checks` prints it (the command tools/deko3d_shaders.py runs). SPIRV-Cross 41c2648c (switch2/drako3d_shaders.sh's
// commit), its sources built in (shaderkit.cmake). Checked on the PC against that command for all 1202 shaders.
#include "deko3d_glsl.h"

#include <spirv_glsl.hpp>

#include <exception>
#include <utility>

namespace shaderkit::deko3d {

bool VulkanGlsl(std::vector<uint32_t> spirv, std::string &out, std::string &error) {
  try {
    spirv_cross::CompilerGLSL compiler(std::move(spirv));
    spirv_cross::CompilerGLSL::Options options = compiler.get_common_options();
    options.version = 460;
    options.es = false;
    options.vulkan_semantics = true;
    options.relax_nan_checks = true;
    compiler.set_common_options(options);
    // The command's defaults otherwise, and its reflection call before compiling.
    (void)compiler.get_shader_resources();
    out = compiler.compile();
    return true;
  } catch (const std::exception &e) {
    error = std::string("SPIRV-Cross: ") + e.what();
    return false;
  }
}

}  // namespace shaderkit::deko3d
