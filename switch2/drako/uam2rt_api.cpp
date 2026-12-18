// Switch 2 (drako3d): uam's interface (uam_api.h) on libounce's run-time compiler. The GLSL plume's deko3d back end
// writes for uam goes through glslang to SPIR-V (Vulkan rules, set 0; a binding number is the deko3d slot, numbered
// per kind as uam does), and uam2rt compiles the SPIR-V to a DKSH for the Switch 2's GPU (SM 8.6).
#include "uam_api.h"
#include "vulkan_glsl.hpp"

#include <uam2rt.h>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <cstdlib>
#include <cstring>
#include <mutex>

namespace uam {
static_assert(int(Stage::Vertex) == Uam2rtStage_Vertex && int(Stage::TessCtrl) == Uam2rtStage_TessCtrl &&
              int(Stage::TessEval) == Uam2rtStage_TessEval && int(Stage::Geometry) == Uam2rtStage_Geometry &&
              int(Stage::Fragment) == Uam2rtStage_Fragment && int(Stage::Compute) == Uam2rtStage_Compute);
namespace {
std::mutex g_mutex;
bool g_glslang = false;
bool g_uam2 = false;

bool to_spirv(Stage stage, const char* glsl, std::vector<uint32_t>* words, std::string* log) {
    const EShLanguage lang = stage == Stage::Vertex     ? EShLangVertex
                             : stage == Stage::Fragment ? EShLangFragment
                             : stage == Stage::Geometry ? EShLangGeometry
                             : stage == Stage::TessCtrl ? EShLangTessControl
                             : stage == Stage::TessEval ? EShLangTessEvaluation
                                                        : EShLangCompute;
    const std::string src = swdk_s2::vulkan_glsl(glsl);
    const char* text = src.c_str();
    glslang::TShader shader(lang);
    shader.setStrings(&text, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    shader.setAutoMapLocations(true);
    const EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 460, false, messages)) {
        *log = std::string("glslang: ") + shader.getInfoLog() + shader.getInfoDebugLog();
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        *log = std::string("glslang: ") + program.getInfoLog();
        return false;
    }
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(lang), *words, &options);
    if (words->empty()) {
        *log = "glslang: no SPIR-V";
        return false;
    }
    return true;
}
}  // namespace

void setBanjoFlags(unsigned) {}  // banjo-nx nv50_ir passes: not in uam2rt

void init(bool) {
    std::lock_guard lock(g_mutex);
    if (!g_glslang) g_glslang = glslang::InitializeProcess();
    if (!g_uam2) g_uam2 = uam2rt_init();
}

void shutdown() {
    std::lock_guard lock(g_mutex);
    if (g_uam2) uam2rt_exit();
    g_uam2 = false;
    if (g_glslang) glslang::FinalizeProcess();
    g_glslang = false;
}

Result compile(Stage stage, const char* glsl) {
    Result r;
    std::lock_guard lock(g_mutex);
    if (!g_glslang || !g_uam2) {
        r.log = !g_glslang ? "glslang: not initialized" : "uam2rt: not initialized";
        return r;
    }
    std::vector<uint32_t> words;
    if (!to_spirv(stage, glsl, &words, &r.log)) return r;
    size_t size = 0;
    char* log = nullptr;
    void* dksh = uam2rt_compile_spirv(words.data(), words.size(), static_cast<Uam2rtStage>(stage), "main", nullptr, 0,
                                      &size, &log);
    if (log) {
        if (!r.log.empty()) r.log += '\n';
        r.log += log;
        std::free(log);
    }
    if (dksh) {
        const uint8_t* p = static_cast<const uint8_t*>(dksh);
        r.dksh.assign(p, p + size);
        std::free(dksh);
        r.ok = !r.dksh.empty();
    }
    return r;
}

}  // namespace uam
