/**
 * @file    gpu/render/shader_library.cpp
 */
#include "renut_engine/gpu/render/shader_library.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <smolv.h>
#include <xxhash.h>
#include <zstd.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_deko3d.h"  // banjo-nx (2026-10-17): the deko3d back end's GLSL package
#endif

REXCVAR_DEFINE_STRING(renut_shader_capture_dir, "shader_capture", "Nuts&Bolts/Graphics",
                      "Where shaders missing from the shader cache are written; the next build "
                      "recompiles them into the cache");

namespace renut::gpu {

namespace {

struct DecompressedCache {
  std::once_flag once;
  std::atomic<bool> ready{false};  // Switch 2: set after the once (Decompress)
  std::vector<uint8_t> bytes;
};

DecompressedCache g_spirv;
#if defined(_WIN32)
DecompressedCache g_dxil;
#endif
std::atomic<uint64_t> g_decompressed_bytes{0};  // ShaderCacheHostBytes

const uint8_t *Decompress(DecompressedCache &cache, const uint8_t *compressed,
                          size_t compressed_size, size_t decompressed_size, const char *name) {
  // Switch 2 (2026-12-16): the toolchain's call_once takes a process-wide lock at every call (render_thread.cpp,
  // Start): a flag read once the cache is filled.
  if (cache.ready.load(std::memory_order_acquire)) [[likely]]
    return cache.bytes.empty() ? nullptr : cache.bytes.data();
  std::call_once(cache.once, [&] {
    cache.bytes.resize(decompressed_size);
    const size_t n = ZSTD_decompress(cache.bytes.data(), decompressed_size, compressed,
                                     compressed_size);
    if (ZSTD_isError(n) || n != decompressed_size) {
      RGPU_ERROR("{} shader cache decompression failed", name);
      cache.bytes.clear();
      cache.bytes.shrink_to_fit();
    }
    g_decompressed_bytes.fetch_add(cache.bytes.capacity(), std::memory_order_relaxed);
  });
  cache.ready.store(true, std::memory_order_release);
  return cache.bytes.empty() ? nullptr : cache.bytes.data();
}

std::mutex g_capture_mutex;
std::unordered_set<uint64_t> g_captured;  // CaptureMissingShader

} // namespace

uint64_t HashShaderContainer(const uint8_t *container) {
  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  const size_t size = size_t(u32(header->virtualSize)) + u32(header->physicalSize);
  return XXH3_64bits(container, size);
}

const ShaderCacheEntry *FindShaderEntry(uint64_t hash) {
  if (g_shaderCacheLayout != kShaderCacheLayout) {
    static bool logged = false;
    if (!logged) {
      RGPU_ERROR("Shader cache layout {} does not match the renderer's {}; rebuild it",
                 g_shaderCacheLayout, kShaderCacheLayout);
      logged = true;
    }
    return nullptr;
  }
  const ShaderCacheEntry *begin = g_shaderCacheEntries;
  const ShaderCacheEntry *end = begin + g_shaderCacheEntryCount;
  const ShaderCacheEntry *it = std::lower_bound(
      begin, end, hash, [](const ShaderCacheEntry &e, uint64_t h) { return e.hash < h; });
  return (it != end && it->hash == hash) ? it : nullptr;
}

void ShaderBoolSpecMask(const ShaderCacheEntry &entry, uint32_t mask[8]) {
  std::fill(mask, mask + 8, 0u);
#if defined(PLUME_DEKO3D)
  // banjo-nx: the GLSL package lists them (the SPIR-V cache need not be unpacked for deko3d).
  if (IsDeko3D()) {
    banjo::renut_gpu::deko3d::BoolSpecMask(entry.hash, mask);
    return;
  }
#endif
  if (!IsVulkan() || entry.spirvSize == 0)
    return;
  const uint8_t *cache = Decompress(g_spirv, g_compressedSpirvCache, g_spirvCacheCompressedSize,
                                    g_spirvCacheDecompressedSize, "SPIR-V");
  if (!cache)
    return;
  const uint8_t *smol = cache + entry.spirvOffset;
  std::vector<uint8_t> spirv(smolv::GetDecodedBufferSize(smol, entry.spirvSize));
  if (spirv.size() < 20 || !smolv::Decode(smol, entry.spirvSize, spirv.data(), spirv.size()))
    return;
  // After the five header words, each instruction's first word is (word count << 16) | opcode. OpDecorate (71):
  // target, decoration, literals; SpecId is decoration 1.
  const auto *words = reinterpret_cast<const uint32_t *>(spirv.data());
  const size_t count = spirv.size() / 4;
  for (size_t i = 5; i < count;) {
    const uint32_t length = words[i] >> 16, opcode = words[i] & 0xFFFF;
    if (length == 0)
      break;
    if (opcode == 71 && length >= 4 && i + 3 < count && words[i + 2] == 1) {
      const uint32_t id = words[i + 3];
      if (id >= 1000 && id < 1256)
        mask[(id - 1000) / 32] |= 1u << ((id - 1000) % 32);
    }
    i += length;
  }
}

std::unique_ptr<plume::RenderShader> CreateCachedShader(plume::RenderDevice *device,
                                                        const ShaderCacheEntry &entry) {
  if (!device)
    return nullptr;

#if defined(PLUME_DEKO3D)
  // banjo-nx (2026-10-17): the deko3d back end's GLSL for uam, from the package in the NRO.
  if (IsDeko3D())
    return banjo::renut_gpu::deko3d::CreateGameShader(device, entry.hash);
#endif

  if (IsVulkan()) {
    const uint8_t *cache = Decompress(g_spirv, g_compressedSpirvCache, g_spirvCacheCompressedSize,
                                      g_spirvCacheDecompressedSize, "SPIR-V");
    if (!cache || entry.spirvSize == 0)
      return nullptr;
    const uint8_t *smol = cache + entry.spirvOffset;
    std::vector<uint8_t> spirv(smolv::GetDecodedBufferSize(smol, entry.spirvSize));
    if (spirv.empty() || !smolv::Decode(smol, entry.spirvSize, spirv.data(), spirv.size())) {
      RGPU_ERROR("SPIR-V decode failed for shader {:016X}", entry.hash);
      return nullptr;
    }
    return device->createShader(spirv.data(), spirv.size(), "main",
                                plume::RenderShaderFormat::SPIRV);
  }

#if defined(_WIN32)
  const uint8_t *cache = Decompress(g_dxil, g_compressedDxilCache, g_dxilCacheCompressedSize,
                                    g_dxilCacheDecompressedSize, "DXIL");
  if (!cache || entry.dxilSize == 0)
    return nullptr;
  return device->createShader(cache + entry.dxilOffset, entry.dxilSize, "main",
                              plume::RenderShaderFormat::DXIL);
#else
  return nullptr;
#endif
}

namespace {

// The entry's SPIR-V words (Vulkan only), or empty.
std::vector<uint32_t> SpirvWords(const ShaderCacheEntry &entry) {
  std::vector<uint32_t> words;
  if (!IsVulkan() || entry.spirvSize == 0)
    return words;
  const uint8_t *cache = Decompress(g_spirv, g_compressedSpirvCache, g_spirvCacheCompressedSize,
                                    g_spirvCacheDecompressedSize, "SPIR-V");
  if (!cache)
    return words;
  const uint8_t *smol = cache + entry.spirvOffset;
  const size_t bytes = smolv::GetDecodedBufferSize(smol, entry.spirvSize);
  if (bytes < 20 || bytes % 4)
    return words;
  words.resize(bytes / 4);
  if (!smolv::Decode(smol, entry.spirvSize, words.data(), bytes))
    words.clear();
  return words;
}

// SPIR-V opcodes and enums used below.
constexpr uint32_t kOpNop = 0, kOpEntryPoint = 15, kOpVariable = 59, kOpStore = 62, kOpAccessChain = 65,
                   kOpInBoundsAccessChain = 66, kOpDecorate = 71;
constexpr uint32_t kDecorationLocation = 30, kStorageInput = 1, kStorageOutput = 3;

// Location decorations: id -> location.
std::unordered_map<uint32_t, uint32_t> Locations(const std::vector<uint32_t> &w) {
  std::unordered_map<uint32_t, uint32_t> out;
  for (size_t i = 5; i < w.size();) {
    const uint32_t length = w[i] >> 16, op = w[i] & 0xFFFF;
    if (length == 0 || i + length > w.size())
      break;
    if (op == kOpDecorate && length >= 4 && w[i + 2] == kDecorationLocation)
      out[w[i + 1]] = w[i + 3];
    i += length;
  }
  return out;
}

}  // namespace

uint32_t PixelShaderInputLocations(const ShaderCacheEntry &entry) {
  static std::mutex mutex;
  static std::unordered_map<const ShaderCacheEntry *, uint32_t> memo;
  {
    std::lock_guard lock(mutex);
    if (auto it = memo.find(&entry); it != memo.end())
      return it->second;
  }
  const std::vector<uint32_t> w = SpirvWords(entry);
  uint32_t mask = ~0u;
  if (!w.empty()) {
    const auto locations = Locations(w);
    std::unordered_set<uint32_t> interface_ids, inputs;
    for (size_t i = 5; i < w.size();) {
      const uint32_t length = w[i] >> 16, op = w[i] & 0xFFFF;
      if (length == 0 || i + length > w.size())
        break;
      if (op == kOpEntryPoint && length >= 4) {
        // Execution model, function id, the name (a nul-terminated string in words), then the interface ids.
        size_t j = i + 3;
        while (j < i + length) {
          const uint32_t word = w[j++];
          if ((word >> 24) == 0 || ((word >> 16) & 0xFF) == 0 || ((word >> 8) & 0xFF) == 0 || (word & 0xFF) == 0)
            break;
        }
        for (; j < i + length; ++j)
          interface_ids.insert(w[j]);
      } else if (op == kOpVariable && length >= 4 && w[i + 3] == kStorageInput) {
        inputs.insert(w[i + 2]);
      }
      i += length;
    }
    mask = 0;
    for (uint32_t id : interface_ids) {
      if (!inputs.count(id))
        continue;
      auto it = locations.find(id);
      if (it == locations.end())
        continue;  // a built-in (the position)
      if (it->second >= 32) {
        mask = ~0u;
        break;
      }
      mask |= 1u << it->second;
    }
  }
  std::lock_guard lock(mutex);
  memo[&entry] = mask;
  return mask;
}

std::unique_ptr<plume::RenderShader> CreateCachedShaderOutputs(plume::RenderDevice *device,
                                                               const ShaderCacheEntry &entry, uint32_t keep,
                                                               uint32_t *removed) {
  if (removed)
    *removed = 0;
  if (!device)
    return nullptr;
  std::vector<uint32_t> w = SpirvWords(entry);
  if (w.empty())
    return nullptr;
  const auto locations = Locations(w);
  // The outputs to drop, then the access chains into them (a store through one is a store to the output).
  std::unordered_set<uint32_t> dropped;
  for (size_t i = 5; i < w.size();) {
    const uint32_t length = w[i] >> 16, op = w[i] & 0xFFFF;
    if (length == 0 || i + length > w.size())
      return nullptr;
    if (op == kOpVariable && length >= 4 && w[i + 3] == kStorageOutput) {
      auto it = locations.find(w[i + 2]);
      if (it != locations.end() && (it->second >= 32 || !((keep >> it->second) & 1)))
        dropped.insert(w[i + 2]);
    } else if ((op == kOpAccessChain || op == kOpInBoundsAccessChain) && length >= 4 && dropped.count(w[i + 3])) {
      dropped.insert(w[i + 2]);
    }
    i += length;
  }
  uint32_t stores = 0;
  for (size_t i = 5; i < w.size();) {
    const uint32_t length = w[i] >> 16, op = w[i] & 0xFFFF;
    if (op == kOpStore && length >= 3 && dropped.count(w[i + 1])) {
      for (uint32_t k = 0; k < length; ++k)
        w[i + k] = (1u << 16) | kOpNop;
      ++stores;
    }
    i += length;
  }
  if (removed)
    *removed = stores;
  return device->createShader(w.data(), w.size() * 4, "main", plume::RenderShaderFormat::SPIRV);
}

uint64_t ShaderCacheHostBytes() {
  return g_decompressed_bytes.load(std::memory_order_relaxed);
}

void CaptureMissingShader(const uint8_t *container, bool pixel_shader, uint64_t hash) {
  std::lock_guard lock(g_capture_mutex);
  if (!g_captured.insert(hash).second)
    return;

  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  const size_t size = size_t(u32(header->virtualSize)) + u32(header->physicalSize);
  // banjo-nx: next to the executable (on the Switch, the NRO's folder), not the working directory.
  const std::filesystem::path dir = banjo::renut_gpu::NextToExecutable(REXCVAR_GET(renut_shader_capture_dir));
  const std::filesystem::path path =
      dir / fmt::format("{}_{:016x}.bin", pixel_shader ? "ps" : "vs", hash);

  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  std::ofstream out(path, std::ios::binary);
  if (out)
    out.write(reinterpret_cast<const char *>(container), std::streamsize(size));
  if (!out) {
    RGPU_WARN("Shader {:016X} is not in the shader cache and could not be captured to {}", hash,
              path.string());
    return;
  }
  RGPU_WARN("Shader {:016X} is not in the shader cache: captured to {}, the next build adds it",
            hash, path.string());
}

} // namespace renut::gpu
