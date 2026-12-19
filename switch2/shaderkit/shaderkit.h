// Switch 2 port: the game's shader cache built from the player's own game files, on the console at the first start
// (MGR_SD_SHADERS), instead of a cache made on a PC and linked into the NRO. Nothing here holds game data: the shaders
// are read from <game_root>/media/data000.cpk and the cache file is written next to the NRO.
//
// Steps (the PC chain of switch2/host_shaders.sh, with glslang in DXC's place):
//   1. the CPK's table of contents, each entry (CRILAYLA-decompressed) scanned for Xenos shader containers
//      (tools/installer_probe/cpk_toc.py, cpk_shader_scan.cpp);
//   2. each container translated to HLSL by Renut's XenosRecomp (ShaderRecompiler, RENUT_RECOMP). The early alpha pass
//      of the PC chain (tools/renut_early_alpha.py) copies nothing for MGR: it is left out;
//   3. the HLSL made readable for glslang (HlslForGlslang: the forms DXC accepts and glslang does not);
//   4. glslang (HLSL -> SPIR-V 1.0, Vulkan 1.0), then the interface DXC gives (PostGlslang: descriptor heaps as runtime
//      arrays, image depth "unknown"), then spirv-opt's -O and --trim-capabilities;
//   5. SMOL-V, zstd, and the file (CacheHeader below) the renderer loads (sd_shaders.cpp).
// The same chain as switch2/glslang-test (glslangValidator, spirv-opt), validated on the console with an embedded cache
// (mgr_164, build s2.79-glslang: same image). On the PC (2026-12-18, shaderkit_host): the same SPIR-V as that chain for
// all 1202 shaders, and the same entries, vertex inputs and literals as the DXC cache.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace shaderkit {

// The cache file: this header, the entries, the vertex inputs, the literals (each array as the renderer's structs in
// gpu/shaders/shader_cache.h, with the extra zero element the generated cache has), then the zstd blob of the
// SMOL-V shaders. check is XXH3_64 of everything after the header.
struct CacheHeader {
  char magic[8];               // "MGRSHDR\0"
  uint32_t format;             // kFormat
  uint32_t layout;             // kShaderCacheLayout of the renderer it was made for
  uint32_t entryCount;
  uint32_t vertexInputCount;   // without the extra element
  uint32_t literalCount;       // without the extra element
  uint32_t entrySize, vertexInputSize, literalSize;  // sizeof of each struct, checked on load
  uint64_t spirvCompressedSize;
  uint64_t spirvDecompressedSize;
  uint64_t source;             // Source() of the CPK it was made from
  uint64_t check;
};
constexpr uint32_t kFormat = 1;

// MGR_DRAKO3D: the game shaders' GLSL for uam2rt, in tools/deko3d_shader_package.py's format (the renderer's
// banjo_renut_deko3d.cpp reads it), without a dictionary: one zstd frame per shader. check (the format's two reserved
// words) is XXH3_64 of everything after the header, for sd_shaders.cpp.
#pragma pack(push, 1)
struct PackageHeader {
  char magic[4];  // "BDKG"
  uint32_t version;  // 1
  uint32_t count, dictSize, tableOffset, dataOffset;
  uint64_t check;
};
struct PackageEntry {
  uint64_t hash;
  uint32_t offset, compressedSize, size, stage;  // stage: 0 vertex, 4 fragment (DkStage)
  uint32_t boolMask[8];  // the boolean specialization constants (ids 1000..1255) the shader has
};
#pragma pack(pop)
static_assert(sizeof(PackageHeader) == 32 && sizeof(PackageEntry) == 56, "tools/deko3d_shader_package.py's format");

// The stages, for the progress callback.
enum Stage { kStageScan = 0, kStageTranslate = 1, kStageWrite = 2 };

struct Options {
  unsigned threads = 1;
  // Runs work(0) .. work(threads - 1) at once and returns when all have returned; empty: std::thread. The console's
  // own threads (stack size, cores) come from here.
  std::function<void(unsigned threads, const std::function<void(unsigned)> &work)> parallel;
  // Host tests: per shader, <dumpDir>/<ps|vs>_<hash>.hlsl (as glslang reads it), .raw.spv (glslang), .spv (final),
  // and with deko3dPackage .glsl (what uam2rt compiles).
  std::string dumpDir;
  // MGR_DRAKO3D: the shaders made for deko3d (-DBANJO_DEKO3D, no Y inversion), and their GLSL for uam2rt written to
  // this package before the cache file (SPIRV-Cross, then tools/deko3d_glsl.py's conversion: deko3d_glsl.h). The
  // cache's SPIR-V is then the deko3d one, which the deko3d back end does not read. Empty: the Vulkan build's cache.
  std::string deko3dPackage;
};

// The CPK's size and modification time folded into one number: a cache made from another copy is made again.
uint64_t Source(const std::string &cpkPath);

// Builds outPath from gameRoot/media/data000.cpk. progress(stage, done, total) is called from the building threads.
bool Build(const std::string &gameRoot, const std::string &outPath, const std::string &commonHlsl,
           const Options &options, const std::function<void(int, size_t, size_t)> &progress, std::string &error);

// XenosRecomp's shader_common.h, the text every translated shader includes (built in: shaderkit_common.cpp).
const std::string &CommonHlsl();

// The pieces, for tests.
std::string HlslForGlslang(const std::string &hlsl);
bool PostGlslang(const std::vector<uint32_t> &in, std::vector<uint32_t> &out, std::string &error);

}  // namespace shaderkit
