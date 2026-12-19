// Switch 2 port (MGR_SD_SHADERS): the shader table of gpu/shaders/shader_cache.h, from cache/mgr_shaders.bin next to
// the NRO instead of a generated shader_cache_switch.cpp (sd_shaders.h). Takes that file's place in the build
// (cmake/mgr_renut_gpu.cmake).
#include "sd_shaders.h"

#include "shaderkit.h"
#include "renut_engine/gpu/shaders/shader_cache.h"

#include <rex/filesystem.h>
#include <rex/logging.h>

#include <xxhash.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>

#if defined(__SWITCH__)
#include <pthread.h>
#include <threading_switch.h>
#endif

#if !defined(MGR_SD_SHADERS)
#error "sd_shaders.cpp is the MGR_SD_SHADERS build's shader table"
#endif

// The table the renderer reads (shader_cache.h's MGR_SD_SHADERS declarations): empty until loaded.
ShaderCacheEntry *g_shaderCacheEntries = nullptr;
size_t g_shaderCacheEntryCount = 0;
ShaderVertexInput *g_shaderVertexInputs = nullptr;
ShaderLiteral *g_shaderLiterals = nullptr;
extern const uint32_t g_shaderCacheLayout = kShaderCacheLayout;
const uint8_t g_compressedDxilCache[] = {0};  // Windows only
const size_t g_dxilCacheCompressedSize = 0;
const size_t g_dxilCacheDecompressedSize = 0;
extern "C" {
const uint8_t *g_compressedSpirvCache = nullptr;
}
size_t g_spirvCacheCompressedSize = 0;
size_t g_spirvCacheDecompressedSize = 0;

namespace mgr::sd_shaders {
namespace {

std::string g_cpk;     // <game_root>/media/data000.cpk
std::string g_file;    // <NRO folder>/cache/mgr_shaders.bin (mgr_shaders_drako.bin)
std::vector<uint8_t> g_data;  // the loaded file, kept for the life of the process
#if defined(MGR_SD_DEKO3D)
std::string g_package;          // <NRO folder>/cache/deko3d_glsl.bin
std::vector<uint8_t> g_glsl;    // the loaded package, kept for the life of the process
#endif

std::vector<uint8_t> ReadAll(const std::string &path) {
  std::vector<uint8_t> data;
  std::unique_ptr<FILE, int (*)(FILE *)> f(std::fopen(path.c_str(), "rb"), std::fclose);
  if (!f)
    return data;
  uint8_t buffer[1 << 16];
  for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f.get())) > 0;)
    data.insert(data.end(), buffer, buffer + n);
  return data;
}

#if defined(MGR_SD_DEKO3D)
// The package, made with the table (Build writes it first): one entry per shader, checked from end to end.
bool LoadPackage(uint32_t shaders, std::string &why) {
  std::vector<uint8_t> data = ReadAll(g_package);
  shaderkit::PackageHeader h{};
  if (data.size() < sizeof(h))
    return why = g_package + ": missing or too short", false;
  std::memcpy(&h, data.data(), sizeof(h));
  if (std::memcmp(h.magic, "BDKG", 4) != 0 || h.version != 1 || h.dictSize != 0 ||
      h.tableOffset != sizeof(h) || h.count != shaders ||
      uint64_t(h.tableOffset) + uint64_t(h.count) * sizeof(shaderkit::PackageEntry) > h.dataOffset ||
      h.dataOffset > data.size())
    return why = g_package + ": another format or another table's", false;
  if (XXH3_64bits(data.data() + sizeof(h), data.size() - sizeof(h)) != h.check)
    return why = g_package + ": damaged", false;
  g_glsl = std::move(data);
  REXLOG_INFO("[sd-shaders] {}: {} shaders, {} KB", g_package, h.count, g_glsl.size() >> 10);
  return true;
}
#endif
std::atomic<bool> g_ready{false};

// The file, checked from end to end: anything else (another CPK, another format, a cut-off write) is built again.
bool Load(std::string &why) {
  std::vector<uint8_t> data = ReadAll(g_file);
  if (data.empty())
    return why = "no file", false;
  shaderkit::CacheHeader h{};
  if (data.size() < sizeof(h))
    return why = "too short", false;
  std::memcpy(&h, data.data(), sizeof(h));
  if (std::memcmp(h.magic, "MGRSHDR", 8) != 0 || h.format != shaderkit::kFormat || h.layout != kShaderCacheLayout ||
      h.entrySize != sizeof(ShaderCacheEntry) || h.vertexInputSize != sizeof(ShaderVertexInput) ||
      h.literalSize != sizeof(ShaderLiteral))
    return why = "another format", false;
  if (h.source != shaderkit::Source(g_cpk))
    return why = "made from another data000.cpk", false;
  const size_t entries = size_t(h.entryCount) * sizeof(ShaderCacheEntry);
  const size_t inputs = (size_t(h.vertexInputCount) + 1) * sizeof(ShaderVertexInput);
  const size_t literals = (size_t(h.literalCount) + 1) * sizeof(ShaderLiteral);
  if (!h.entryCount || data.size() != sizeof(h) + entries + inputs + literals + h.spirvCompressedSize)
    return why = "wrong size", false;
  if (XXH3_64bits(data.data() + sizeof(h), data.size() - sizeof(h)) != h.check)
    return why = "damaged", false;
#if defined(MGR_SD_DEKO3D)
  if (!LoadPackage(h.entryCount, why))
    return false;
#endif
  g_data = std::move(data);
  uint8_t *p = g_data.data() + sizeof(h);
  g_shaderCacheEntries = reinterpret_cast<ShaderCacheEntry *>(p);
  g_shaderVertexInputs = reinterpret_cast<ShaderVertexInput *>(p + entries);
  g_shaderLiterals = reinterpret_cast<ShaderLiteral *>(p + entries + inputs);
  g_compressedSpirvCache = p + entries + inputs + literals;
  g_spirvCacheCompressedSize = size_t(h.spirvCompressedSize);
  g_spirvCacheDecompressedSize = size_t(h.spirvDecompressedSize);
  g_shaderCacheEntryCount = h.entryCount;
  g_ready.store(true, std::memory_order_release);
  REXLOG_INFO("[sd-shaders] {}: {} shaders, SPIR-V {} bytes ({} compressed)", g_file, h.entryCount,
              h.spirvDecompressedSize, h.spirvCompressedSize);
  return true;
}

#if defined(__SWITCH__)
// The building threads: Horizon threads through pthreads with a stack for glslang's recursion, one preferred core each
// (the process's three), in the time-sliced band.
struct Worker {
  const std::function<void(unsigned)> *work;
  unsigned index;
};
void *RunWorker(void *arg) {
  const auto *w = static_cast<Worker *>(arg);
  RexSwitchSetCurrentThreadPriorityOk(REX_SWITCH_PRIO_GUEST);
  RexSwitchSetCurrentThreadCore(int(w->index % 3));
  (*w->work)(w->index);
  return nullptr;
}
void Parallel(unsigned count, const std::function<void(unsigned)> &work) {
  std::vector<Worker> workers(count);
  std::vector<pthread_t> threads;
  for (unsigned i = 0; i < count; ++i) {
    workers[i] = {&work, i};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4u << 20);
    pthread_t thread;
    const int error = pthread_create(&thread, &attr, RunWorker, &workers[i]);
    pthread_attr_destroy(&attr);
    if (error)
      REXLOG_WARN("[sd-shaders] building thread {} not created ({})", i, error);
    else
      threads.push_back(thread);
  }
  if (threads.empty())  // at least the work itself, on this thread
    work(0);
  for (pthread_t t : threads)
    pthread_join(t, nullptr);
}
#endif

}  // namespace

void Init(const std::string &game_root) {
  g_cpk = (std::filesystem::path(game_root) / "media" / "data000.cpk").string();
#if defined(MGR_SD_DEKO3D)
  g_file = (rex::filesystem::GetExecutableFolder() / "cache" / "mgr_shaders_drako.bin").string();
  g_package = (rex::filesystem::GetExecutableFolder() / "cache" / "deko3d_glsl.bin").string();
#else
  g_file = (rex::filesystem::GetExecutableFolder() / "cache" / "mgr_shaders.bin").string();
#endif
  std::string why;
  if (!Load(why))
    REXLOG_INFO("[sd-shaders] {}: {}; the shaders are built from {} before the game starts", g_file, why, g_cpk);
}

bool Ready() {
  return g_ready.load(std::memory_order_acquire);
}

#if defined(MGR_SD_DEKO3D)
bool Deko3DPackage(const uint8_t *&data, size_t &size) {
  if (!Ready())
    return false;
  data = g_glsl.data();
  size = g_glsl.size();
  return true;
}
#endif

std::string PipelineTag() {
  char tag[96];
  std::snprintf(tag, sizeof(tag), "renut|layout %u|sd %u %016llX", unsigned(kShaderCacheLayout),
                unsigned(shaderkit::kFormat), static_cast<unsigned long long>(shaderkit::Source(g_cpk)));
  return tag;
}

bool Build(const std::function<void(int, size_t, size_t)> &progress, std::string &error) {
  const auto start = std::chrono::steady_clock::now();
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(g_file).parent_path(), ec);
  shaderkit::Options options;
#if defined(MGR_SD_DEKO3D)
  options.deko3dPackage = g_package;
#endif
#if defined(__SWITCH__)
  options.threads = 3;
  options.parallel = Parallel;
#else
  options.threads = std::max(1u, std::thread::hardware_concurrency());
#endif
  const std::string root = std::filesystem::path(g_cpk).parent_path().parent_path().string();
  REXLOG_INFO("[sd-shaders] building {} from {} ({} threads)", g_file, g_cpk, options.threads);
  // Each stage's end in the log, for the console's timings.
  std::atomic<int> logged{-1};
  auto timed = [&](int stage, size_t done, size_t total) {
    if (done == total && total) {
      int previous = logged.load();
      while (previous < stage && !logged.compare_exchange_weak(previous, stage)) {
      }
      if (previous < stage)
        REXLOG_INFO("[sd-shaders] stage {} done ({} items) at {:.1f} s", stage, total,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    progress(stage, done, total);
  };
  if (!shaderkit::Build(root, g_file, shaderkit::CommonHlsl(), options, timed, error)) {
    REXLOG_ERROR("[sd-shaders] build failed: {}", error);
    return false;
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::string why;
  if (!Load(why)) {
    error = "the new file does not load: " + why;
    REXLOG_ERROR("[sd-shaders] {}", error);
    return false;
  }
  REXLOG_INFO("[sd-shaders] built in {:.1f} s", seconds);
  return true;
}

}  // namespace mgr::sd_shaders
