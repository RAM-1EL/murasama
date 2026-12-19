// Host test of deko3d_glsl.h against the Python tools (switch2/shaderkit/build.sh deko3d-test):
//   deko3d_test spirv <dir of <stem>.spv> <dir of `spirv-cross <stem>.spv --version 460 --vulkan-semantics
//               --relax-nan-checks`'s output: <stem>.vk.glsl>      VulkanGlsl against the command
//   deko3d_test <dir of <stem>.vk.glsl> <dir of tools/deko3d_glsl.py's output: <stem>.glsl>
//               NormalizeGlslangNames and Convert against the Python tool (on the normalized text)
// <stem> is <vs|ps>_<HASH>. Exit status 0 when every shader converts and matches byte for byte.
#include "deko3d_glsl.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool Read(const fs::path &p, std::string &out) {
  std::ifstream f(p, std::ios::binary);
  if (!f)
    return false;
  std::ostringstream s;
  s << f.rdbuf();
  out = s.str();
  return true;
}

// deko3d_test spirv <dir of <stem>.spv> <dir of the spirv-cross command's <stem>.vk.glsl>
static int SpirvTest(const char *spvDir, const char *vkDir) {
  size_t total = 0, same = 0, failed = 0, differ = 0;
  for (const auto &e : fs::directory_iterator(spvDir)) {
    const std::string file = e.path().filename().string();
    if (file.size() < 5 || file.compare(file.size() - 4, 4, ".spv") != 0 || file.find(".raw.") != std::string::npos)
      continue;
    const std::string stem = file.substr(0, file.size() - 4);
    ++total;
    std::string bytes, expected, out, error;
    Read(e.path(), bytes);
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    if (!shaderkit::deko3d::VulkanGlsl(std::move(words), out, error)) {
      if (++failed <= 5)
        std::fprintf(stderr, "%s: %s\n", stem.c_str(), error.c_str());
      continue;
    }
    if (!Read(fs::path(vkDir) / (stem + ".vk.glsl"), expected) || expected != out) {
      if (++differ <= 5) {
        std::fprintf(stderr, "%s: differs\n", stem.c_str());
        std::ofstream(fs::path("/tmp") / (stem + ".api.vk.glsl"), std::ios::binary) << out;
      }
      continue;
    }
    ++same;
  }
  std::printf("%zu shaders: %zu identical, %zu different, %zu failed\n", total, same, differ, failed);
  return same == total && total ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc == 4 && std::string(argv[1]) == "spirv")
    return SpirvTest(argv[2], argv[3]);
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <vk glsl dir> <expected glsl dir>\n", argv[0]);
    return 2;
  }
  size_t total = 0, same = 0, failed = 0, differ = 0;
  for (const auto &e : fs::directory_iterator(argv[1])) {
    const std::string file = e.path().filename().string();
    const std::string suffix = ".vk.glsl";
    if (file.size() <= suffix.size() || file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0)
      continue;
    const std::string stem = file.substr(0, file.size() - suffix.size());
    ++total;
    std::string src, expected, out, error;
    Read(e.path(), src);
    if (!shaderkit::deko3d::Convert(shaderkit::deko3d::NormalizeGlslangNames(src), stem.rfind("vs_", 0) == 0, out,
                                    error)) {
      if (++failed <= 5)
        std::fprintf(stderr, "%s: %s\n", stem.c_str(), error.c_str());
      continue;
    }
    if (!Read(fs::path(argv[2]) / (stem + ".glsl"), expected) || expected != out) {
      if (++differ <= 5) {
        std::fprintf(stderr, "%s: differs\n", stem.c_str());
        std::ofstream(fs::path("/tmp") / (stem + ".cpp.glsl"), std::ios::binary) << out;
      }
      continue;
    }
    ++same;
  }
  std::printf("%zu shaders: %zu identical, %zu different, %zu refused\n", total, same, differ, failed);
  return same == total && total ? 0 : 1;
}
