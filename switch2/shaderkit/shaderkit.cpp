// Switch 2 port: the shader cache from the player's own game files (see shaderkit.h).
#include "shaderkit.h"
#if defined(SHADERKIT_DEKO3D)
#include "deko3d_glsl.h"
#endif

#include "shader_recompiler.h"  // Renut's XenosRecomp (thirdparty/reblue-XenosRecomp, RENUT_RECOMP)
#include "gpu/shaders/shader_cache.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <spirv-tools/optimizer.hpp>

#include <smolv.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <zstd.h>

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace shaderkit {
namespace {

// ---------------------------------------------------------------------------------------------------------------------
// 1. The CPK (tools/installer_probe/cpk_toc.py, cpk_shader_scan.cpp)

uint32_t Be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint16_t Be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }
uint64_t Be64(const uint8_t *p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }
uint64_t Le64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i)
    v = v << 8 | p[i];
  return v;
}

// A @UTF table's rows: the numeric columns by name (strings and data are not needed here).
using UtfRow = std::map<std::string, uint64_t>;
bool ReadUtf(std::vector<uint8_t> b, std::vector<UtfRow> &rows) {
  if (b.size() < 32)
    return false;
  if (memcmp(b.data(), "@UTF", 4) != 0) {  // encrypted
    uint32_t m = 0x655f;
    for (auto &c : b) {
      c ^= uint8_t(m);
      m = (m * 0x4115) & 0xffff;
    }
  }
  if (memcmp(b.data(), "@UTF", 4) != 0)
    return false;
  const uint32_t rowsOff = Be32(&b[8]), strOff = Be32(&b[12]);
  const uint16_t ncol = Be16(&b[24]), rowLen = Be16(&b[26]);
  const uint32_t nrows = Be32(&b[28]);
  const size_t base = 8;
  auto str = [&](uint32_t o) {
    std::string s;
    for (size_t i = base + strOff + o; i < b.size() && b[i]; ++i)
      s += char(b[i]);
    return s;
  };
  static const int kSize[16] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 0, 4, 8, 0, 0, 0, 0};
  auto read = [&](int t, size_t p) -> uint64_t {
    switch (t) {
    case 0: case 1: return b[p];
    case 2: case 3: return Be16(&b[p]);
    case 4: case 5: case 8: case 0xA: return Be32(&b[p]);
    case 6: case 7: return Be64(&b[p]);
    default: return 0;
    }
  };
  struct Col { std::string name; int storage, type; uint64_t constant; };
  std::vector<Col> cols;
  size_t p = 32;
  for (int c = 0; c < ncol; ++c) {
    if (p + 5 > b.size())
      return false;
    const int fl = b[p];
    Col col{str(Be32(&b[p + 1])), fl & 0xF0, fl & 0x0F, 0};
    p += 5;
    if (!kSize[col.type])
      return false;
    if (col.storage == 0x30) {
      col.constant = read(col.type, p);
      p += kSize[col.type];
    }
    cols.push_back(col);
  }
  for (uint32_t r = 0; r < nrows; ++r) {
    size_t q = base + rowsOff + size_t(r) * rowLen;
    UtfRow row;
    for (const auto &col : cols) {
      if (col.storage == 0x50) {
        if (q + kSize[col.type] > b.size())
          return false;
        row[col.name] = read(col.type, q);
        q += kSize[col.type];
      } else if (col.storage == 0x30) {
        row[col.name] = col.constant;
      }
    }
    rows.push_back(std::move(row));
  }
  return true;
}

struct CpkFile { uint64_t offset, size; };

bool CpkToc(FILE *f, std::vector<CpkFile> &files, std::string &error) {
  uint8_t h[0x800];
  if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "CPK ", 4) != 0)
    return error = "data000.cpk: not a CPK", false;
  const uint64_t len = Le64(h + 8);
  if (len > sizeof h - 16)
    return error = "data000.cpk: header too long", false;
  std::vector<UtfRow> hdr;
  if (!ReadUtf(std::vector<uint8_t>(h + 16, h + 16 + len), hdr) || hdr.empty() || !hdr[0].count("TocOffset"))
    return error = "data000.cpk: unreadable header", false;
  const uint64_t toc = hdr[0]["TocOffset"];
  uint8_t t[16];
  if (fseeko(f, off_t(toc), SEEK_SET) != 0 || fread(t, 1, 16, f) != 16)
    return error = "data000.cpk: unreadable table of contents", false;
  std::vector<uint8_t> tb(Le64(t + 8));
  if (tb.size() > (64u << 20) || fread(tb.data(), 1, tb.size(), f) != tb.size())
    return error = "data000.cpk: unreadable table of contents", false;
  std::vector<UtfRow> rows;
  if (!ReadUtf(std::move(tb), rows))
    return error = "data000.cpk: unreadable table of contents", false;
  for (auto &r : rows)
    files.push_back({r["FileOffset"] + toc, r["FileSize"]});
  return true;
}

std::vector<uint8_t> Crilayla(const std::vector<uint8_t> &in) {
  uint32_t usize, hoff;
  memcpy(&usize, &in[8], 4);
  memcpy(&hoff, &in[12], 4);
  if (size_t(hoff) + 0x110 > in.size() || usize > (1u << 30))
    return {};
  std::vector<uint8_t> out(size_t(usize) + 0x100);
  memcpy(out.data(), &in[hoff + 0x10], 0x100);
  long ip = long(in.size()) - 0x100 - 1;
  const long oend = 0x100 + long(usize) - 1;
  uint32_t pool = 0;
  int left = 0;
  long done = 0;
  bool bad = false;
  auto bits = [&](int n) {
    uint32_t v = 0;
    int got = 0;
    while (got < n) {
      if (!left) {
        if (ip < 0) { bad = true; return 0u; }
        pool = in[ip--];
        left = 8;
      }
      const int t = left < n - got ? left : n - got;
      v = (v << t) | ((pool >> (left - t)) & ((1u << t) - 1));
      left -= t;
      got += t;
    }
    return v;
  };
  static const int vle[4] = {2, 3, 5, 8};
  while (done < long(usize) && !bad) {
    if (bits(1)) {
      long back = oend - done + bits(13) + 3, len = 3;
      int lv;
      for (lv = 0; lv < 4; ++lv) {
        const uint32_t t = bits(vle[lv]);
        len += t;
        if (t != (1u << vle[lv]) - 1)
          break;
      }
      if (lv == 4) {
        uint32_t t;
        do { t = bits(8); len += t; } while (t == 255 && !bad);
      }
      for (long i = 0; i < len && done < long(usize); ++i) {
        if (back < 0 || back >= long(out.size())) { bad = true; break; }
        out[oend - done] = out[back--];
        ++done;
      }
    } else {
      out[oend - done] = uint8_t(bits(8));
      ++done;
    }
  }
  return bad ? std::vector<uint8_t>{} : out;
}

// The containers of one CPK entry: cpk_shader_scan.cpp's scan, then XenosRecomp's own test on what it wrote.
void ScanEntry(const std::vector<uint8_t> &b, std::map<uint64_t, std::vector<uint8_t>> &out) {
  for (size_t i = 0; i + 12 <= b.size(); ++i) {
    if (b[i] != 0x10 || b[i + 1] != 0x2A || b[i + 2] != 0x11 || (b[i + 3] & 0xFE) != 0)
      continue;
    const uint32_t h = Be32(&b[i + 4]), u = Be32(&b[i + 8]);
    if (h < 12 || h >= (1u << 20) || !u || u >= (1u << 20) || i + h + u > b.size())
      continue;
    const uint8_t *c = &b[i];
    const size_t size = size_t(h) + u;
    // XenosRecomp (main.cpp) on the file holding just this container: its flags, sizes and two zero fields.
    if (size > sizeof(ShaderContainer) + 1 && (Be32(c) & 0xFFFFFF00) == 0x102A1100 && Be32(c + 0x1C) == 0 &&
        Be32(c + 0x20) == 0) {
      const uint64_t hash = XXH3_64bits(c, size);
      out.try_emplace(hash, c, c + size);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// 3. HLSL for glslang (switch2/glslang-test/fix.py, same results byte for byte)

bool Word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Each maximal run of word characters through f (Python's \b...\b on a whole run).
template <class F>
std::string MapWords(const std::string &s, F f) {
  std::string o;
  o.reserve(s.size() + 1024);
  for (size_t i = 0; i < s.size();) {
    if (!Word(s[i])) {
      o += s[i++];
      continue;
    }
    size_t j = i;
    while (j < s.size() && Word(s[j]))
      ++j;
    o += f(s.substr(i, j - i), j);
    i = j;
  }
  return o;
}

bool Space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

// ^(Texture\w+\s*<\s*float4\s*>)\s+(\w+)\(\s*uint\s+(\w+)\s*\)\s*\{\s*return\s+([^;]+);\s*\}  ->  #define n(a) (e)
std::string TextureHelpersAsMacros(const std::string &s) {
  std::string o;
  size_t copied = 0;
  for (size_t p = 0; p < s.size(); ++p) {
    if (p && s[p - 1] != '\n')
      continue;
    size_t i = p;
    auto lit = [&](const char *t) {
      const size_t n = strlen(t);
      if (s.compare(i, n, t) != 0)
        return false;
      i += n;
      return true;
    };
    auto ws = [&](bool one) {
      const size_t b = i;
      while (i < s.size() && Space(s[i]))
        ++i;
      return !one || i > b;
    };
    auto word = [&](std::string *w) {
      const size_t b = i;
      while (i < s.size() && Word(s[i]))
        ++i;
      if (w)
        *w = s.substr(b, i - b);
      return i > b;
    };
    std::string name, arg;
    if (!lit("Texture") || !word(nullptr) || !ws(false) || !lit("<") || !ws(false) || !lit("float4") || !ws(false) ||
        !lit(">") || !ws(true) || !word(&name) || !lit("(") || !ws(false) || !lit("uint") || !ws(true) ||
        !word(&arg) || !ws(false) || !lit(")") || !ws(false) || !lit("{") || !ws(false) || !lit("return") ||
        !ws(true))
      continue;
    const size_t e0 = i;
    while (i < s.size() && s[i] != ';')
      ++i;
    if (i == e0 || i >= s.size())
      continue;
    std::string expr = s.substr(e0, i - e0);
    ++i;
    ws(false);
    if (!lit("}"))
      continue;
    size_t a = 0, b = expr.size();
    while (a < b && Space(expr[a]))
      ++a;
    while (b > a && Space(expr[b - 1]))
      --b;
    o.append(s, copied, p - copied);
    o += "#define " + name + "(" + arg + ") (" + expr.substr(a, b - a) + ")";
    copied = i;
    p = i - 1;
  }
  o.append(s, copied, std::string::npos);
  return o;
}

// ^([ \t]+)const[ \t]+  ->  \1
std::string DropLocalConst(const std::string &s) {
  std::string o;
  o.reserve(s.size());
  for (size_t p = 0; p < s.size();) {
    size_t e = s.find('\n', p);
    e = e == std::string::npos ? s.size() : e + 1;
    size_t i = p;
    while (i < e && (s[i] == ' ' || s[i] == '\t'))
      ++i;
    if (i > p && s.compare(i, 5, "const") == 0 && i + 5 < e && (s[i + 5] == ' ' || s[i + 5] == '\t')) {
      size_t j = i + 5;
      while (j < e && (s[j] == ' ' || s[j] == '\t'))
        ++j;
      o.append(s, p, i - p);
      o.append(s, j, e - j);
    } else {
      o.append(s, p, e - p);
    }
    p = e;
  }
  return o;
}

// vk::RawBufferLoad<(\w+)>\([^;]*\)(?=;) -> (\1)0 ; vk::RawBufferStore<\w+>\([^;]*\); -> ;
std::string StubRawBuffers(const std::string &s, bool store) {
  const std::string head = store ? "vk::RawBufferStore<" : "vk::RawBufferLoad<";
  std::string o;
  size_t copied = 0, from = 0;
  for (;;) {
    const size_t p = s.find(head, from);
    if (p == std::string::npos)
      break;
    from = p + 1;
    size_t i = p + head.size();
    const size_t t0 = i;
    while (i < s.size() && Word(s[i]))
      ++i;
    if (i == t0 || i + 1 >= s.size() || s[i] != '>' || s[i + 1] != '(')
      continue;
    const std::string type = s.substr(t0, i - t0);
    const size_t open = i + 1, semi = s.find(';', open + 1);
    if (semi == std::string::npos || s[semi - 1] != ')' || semi - 1 < open + 1)
      continue;
    o.append(s, copied, p - copied);
    if (store) {
      o += ";";
      copied = semi + 1;
    } else {
      o += "(" + type + ")0";
      copied = semi;
    }
    from = copied;
  }
  o.append(s, copied, std::string::npos);
  return o;
}

std::string Prelude() {
  std::string p;
  for (const char *t : {"float", "float2", "float3", "float4", "uint", "uint2", "uint3", "uint4", "int", "int2",
                        "int3", "int4", "bool", "bool2", "bool3", "bool4"}) {
    const std::string ts = t;
    const char n = std::isdigit(static_cast<unsigned char>(ts.back())) ? ts.back() : 0;
    p += ts + " select(bool c, " + ts + " a, " + ts + " b) { return c ? a : b; }\n";
    if (n)
      p += ts + " select(bool" + n + " c, " + ts + " a, " + ts + " b) { return c ? a : b; }\n";
  }
  for (const char *t : {"bool", "bool2", "bool3", "bool4"}) {
    const std::string ts = t;
    p += ts + " and(" + ts + " a, " + ts + " b) { return a && b; }\n";
    p += ts + " or(" + ts + " a, " + ts + " b) { return a || b; }\n";
  }
  for (const char *fn : {"any", "all"}) {
    p += std::string("bool ") + fn + "_(bool x) { return x; }\n";
    for (int n = 2; n <= 4; ++n)
      p += std::string("bool ") + fn + "_(bool" + char('0' + n) + " x) { return " + fn + "(x); }\n";
  }
  return p;
}

// ---------------------------------------------------------------------------------------------------------------------
// 4. glslang and the SPIR-V pass

bool Glslang(const std::string &hlsl, bool pixel, bool deko3d, std::vector<uint32_t> &spirv, std::string &error) {
  const EShLanguage stage = pixel ? EShLangFragment : EShLangVertex;
  glslang::TShader shader(stage);
  const char *text = hlsl.c_str();
  shader.setStrings(&text, 1);
  shader.setEntryPoint("main");
  // glslangValidator -D -V -e main -DRENUT_RECOMP -D__spirv__ [--invert-y]: the same environment. For deko3d, as
  // XenosRecomp's BANJO_DEKO3D_SPIRV_DIR compile: -DBANJO_DEKO3D and D3D's clip space (no Y inversion).
  if (deko3d) {
    shader.setPreamble("#define RENUT_RECOMP\n#define __spirv__\n#define BANJO_DEKO3D\n");
  } else {
    shader.setPreamble("#define RENUT_RECOMP\n#define __spirv__\n");
    if (!pixel)
      shader.setInvertY(true);
  }
  shader.setEnvInput(glslang::EShSourceHlsl, stage, glslang::EShClientVulkan, 100);
  shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
  shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
  const EShMessages messages = EShMessages(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl);
  if (!shader.parse(GetDefaultResources(), 100, false, messages)) {
    error = shader.getInfoLog();
    return false;
  }
  glslang::TProgram program;
  program.addShader(&shader);
  if (!program.link(messages) || !program.mapIO()) {
    error = program.getInfoLog();
    return false;
  }
  glslang::SpvOptions options;
  options.disableOptimizer = false;  // as glslangValidator: SPIRV-Tools legalizes the HLSL
  spv::SpvBuildLogger logger;
  glslang::GlslangToSpv(*program.getIntermediate(stage), spirv, &logger, &options);
  if (spirv.empty()) {
    error = logger.getAllMessages();
    return false;
  }
  return true;
}

}  // namespace

std::string HlslForGlslang(const std::string &hlsl) {
  std::string s = MapWords(hlsl, [](const std::string &w, size_t) { return w == "texture" || w == "dword" ? w + "_" : w; });
  s = TextureHelpersAsMacros(s);
  s = MapWords(s, [](const std::string &w, size_t) {
    if (w.size() > 3 && w.compare(w.size() - 3, 3, "ull") == 0 &&
        std::all_of(w.begin(), w.end() - 3, [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
      return w.substr(0, w.size() - 3) + "u";
    return w;
  });
  s = DropLocalConst(s);
  s = StubRawBuffers(s, false);
  s = StubRawBuffers(s, true);
  s = MapWords(s, [&s](const std::string &w, size_t end) {
    return (w == "any" || w == "all") && end < s.size() && s[end] == '(' ? w + "_" : w;
  });
  return Prelude() + s;
}

bool PostGlslang(const std::vector<uint32_t> &in, std::vector<uint32_t> &out, std::string &error) {
  // switch2/glslang-test/post.py: descriptor heaps as runtime arrays (glslang sizes an unsized array to its largest
  // constant index), image depth 2 (as DXC), RuntimeDescriptorArray; then spirv-opt -O --trim-capabilities.
  if (in.size() < 5 || in[0] != 0x07230203)
    return error = "not SPIR-V", false;
  std::set<uint32_t> images;
  for (size_t i = 5; i < in.size();) {
    const uint32_t n = in[i] >> 16, op = in[i] & 0xFFFF;
    if (!n || i + n > in.size())
      return error = "bad SPIR-V", false;
    if ((op == 25 || op == 26 || op == 27) && n >= 2)  // OpTypeImage, OpTypeSampler, OpTypeSampledImage
      images.insert(in[i + 1]);
    i += n;
  }
  std::vector<uint32_t> w(in.begin(), in.begin() + 5);
  bool heap = false;
  size_t lastCapability = 0;
  for (size_t i = 5; i < in.size();) {
    const uint32_t n = in[i] >> 16, op = in[i] & 0xFFFF;
    if (op == 28 && n == 4 && images.count(in[i + 2])) {  // OpTypeArray of an image type: OpTypeRuntimeArray
      w.insert(w.end(), {3u << 16 | 29u, in[i + 1], in[i + 2]});
      heap = true;
    } else {
      const size_t at = w.size();
      w.insert(w.end(), in.begin() + i, in.begin() + i + n);
      if (op == 25 && n >= 5 && w[at + 4] == 0)  // OpTypeImage depth: 0 -> 2
        w[at + 4] = 2;
      if (op == 17)  // OpCapability
        lastCapability = w.size();
    }
    i += n;
  }
  if (heap) {
    if (!lastCapability)
      return error = "no capability", false;
    static const char kExt[] = "SPV_EXT_descriptor_indexing";
    std::vector<uint32_t> ext((sizeof kExt + 3) / 4, 0);
    memcpy(ext.data(), kExt, sizeof kExt);
    std::vector<uint32_t> add = {2u << 16 | 17u, 5302u};  // OpCapability RuntimeDescriptorArray
    add.push_back(uint32_t(1 + ext.size()) << 16 | 10u);  // OpExtension
    add.insert(add.end(), ext.begin(), ext.end());
    w.insert(w.begin() + lastCapability, add.begin(), add.end());
  }
  spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_0);
  std::string messages;
  optimizer.SetMessageConsumer([&messages](spv_message_level_t, const char *, const spv_position_t &, const char *m) {
    messages += m;
    messages += '\n';
  });
  optimizer.RegisterPerformancePasses();
  optimizer.RegisterPass(spvtools::CreateTrimCapabilitiesPass());
  if (!optimizer.Run(w.data(), w.size(), &out))
    return error = "spirv-opt: " + messages, false;
  return true;
}

uint64_t Source(const std::string &cpkPath) {
  struct stat st{};
  if (stat(cpkPath.c_str(), &st) != 0)
    return 0;
  return uint64_t(st.st_size) * 0x9E3779B97F4A7C15ull ^ uint64_t(st.st_mtime);
}

namespace {

struct Shader {
  uint64_t hash;
  const std::vector<uint8_t> *container;
  std::vector<uint8_t> smol;
  ShaderCacheEntry entry{};
  std::vector<ShaderVertexInput> inputs;
  std::vector<ShaderLiteral> literals;
  std::string error;
  // deko3d (Options::deko3dPackage): the GLSL's zstd frame, its size, and the package entry's fields.
  bool pixel = false;
  std::vector<uint8_t> glsl;
  uint32_t glslSize = 0;
  uint32_t boolMask[8] = {};
};

void WriteFile(FILE *f, const void *p, size_t n, bool &ok) { ok = ok && fwrite(p, 1, n, f) == n; }

// Written beside, then put in place: a cut-off write never looks like a finished file.
bool WriteInPlace(const std::string &path, const void *head, size_t headSize, const std::vector<uint8_t> &body,
                  std::string &error) {
  const std::string tmp = path + ".tmp";
  FILE *f = fopen(tmp.c_str(), "wb");
  if (!f)
    return error = "cannot write " + tmp, false;
  bool ok = true;
  WriteFile(f, head, headSize, ok);
  WriteFile(f, body.data(), body.size(), ok);
  ok = fclose(f) == 0 && ok;
  if (!ok)
    return remove(tmp.c_str()), error = "write failed: " + tmp, false;
  remove(path.c_str());  // the SD card's rename does not replace
  if (rename(tmp.c_str(), path.c_str()) != 0)
    return error = "cannot rename " + tmp, false;
  return true;
}

// The deko3d GLSL package (PackageHeader in shaderkit.h): the entries in hash order, then the frames.
bool WritePackage(const std::vector<Shader> &shaders, const std::string &path, std::string &error) {
  std::vector<uint8_t> table, data;
  for (const Shader &s : shaders) {
    PackageEntry e{};
    e.hash = s.hash;
    e.offset = uint32_t(data.size());
    e.compressedSize = uint32_t(s.glsl.size());
    e.size = s.glslSize;
    e.stage = s.pixel ? 4u : 0u;
    memcpy(e.boolMask, s.boolMask, sizeof(e.boolMask));
    table.insert(table.end(), reinterpret_cast<const uint8_t *>(&e), reinterpret_cast<const uint8_t *>(&e) + sizeof(e));
    data.insert(data.end(), s.glsl.begin(), s.glsl.end());
    data.resize((data.size() + 7) & ~size_t(7));
  }
  PackageHeader h{};
  memcpy(h.magic, "BDKG", 4);
  h.version = 1;
  h.count = uint32_t(shaders.size());
  h.dictSize = 0;
  h.tableOffset = sizeof(PackageHeader);
  h.dataOffset = uint32_t(sizeof(PackageHeader) + table.size());
  std::vector<uint8_t> body = std::move(table);
  body.insert(body.end(), data.begin(), data.end());
  h.check = XXH3_64bits(body.data(), body.size());
  return WriteInPlace(path, &h, sizeof(h), body, error);
}

}  // namespace

bool Build(const std::string &gameRoot, const std::string &outPath, const std::string &commonHlsl,
           const Options &options, const std::function<void(int, size_t, size_t)> &progress, std::string &error) {
  // 1. Containers.
  const std::string cpkPath = gameRoot + "/media/data000.cpk";
  std::unique_ptr<FILE, int (*)(FILE *)> cpk(fopen(cpkPath.c_str(), "rb"), fclose);
  if (!cpk)
    return error = "no " + cpkPath, false;
  std::vector<CpkFile> files;
  if (!CpkToc(cpk.get(), files, error))
    return false;
  std::map<uint64_t, std::vector<uint8_t>> containers;
  for (size_t n = 0; n < files.size(); ++n) {
    progress(kStageScan, n, files.size());
    const CpkFile &e = files[n];
    if (!e.size)
      continue;
    if (e.size > (512u << 20))
      return error = "data000.cpk: entry too large", false;
    std::vector<uint8_t> b(e.size);
    if (fseeko(cpk.get(), off_t(e.offset), SEEK_SET) != 0 || fread(b.data(), 1, b.size(), cpk.get()) != b.size())
      return error = "data000.cpk: read failed", false;
    if (b.size() > 16 && memcmp(b.data(), "CRILAYLA", 8) == 0) {
      b = Crilayla(b);
      if (b.empty())
        return error = "data000.cpk: bad CRILAYLA entry", false;
    }
    ScanEntry(b, containers);
  }
  cpk.reset();
  progress(kStageScan, files.size(), files.size());
  if (containers.empty())
    return error = "data000.cpk: no shaders", false;

  // 2-4. Each shader, on the threads.
  static std::once_flag glslangInit;
  std::call_once(glslangInit, [] { glslang::InitializeProcess(); });
  std::vector<Shader> shaders;
  for (auto &[hash, data] : containers)
    shaders.push_back({hash, &data});
  std::atomic<size_t> next{0}, done{0};
  auto work = [&] {
    ShaderRecompiler recompiler;
    for (size_t i; (i = next++) < shaders.size();) {
      Shader &s = shaders[i];
      recompiler = {};
      try {
        recompiler.recompile(s.container->data(), commonHlsl);
      } catch (const std::exception &e) {
        s.error = std::string("translation: ") + e.what();
        continue;
      }
      ShaderCacheEntry &en = s.entry;
      en.hash = s.hash;
      en.specConstantsMask = recompiler.specConstantsMask;
      en.vertexFetchMemoryMask = recompiler.vertexFetchMemoryMask;
      en.textureFetchMask = recompiler.textureFetchMask;
      std::copy(std::begin(recompiler.memExportConstants), std::end(recompiler.memExportConstants),
                std::begin(en.memExportConstants));
      std::copy(std::begin(recompiler.floatConstants), std::end(recompiler.floatConstants),
                std::begin(en.floatConstants));
      en.shaderFlags = recompiler.shaderFlags;
      if (recompiler.isPixelShader) {
        // XenosRecomp's own check (main.cpp, banjo_gpu_depth_only).
        const bool kills = recompiler.out.find("clip(") != std::string::npos;
        const bool depth = recompiler.out.find("SV_Depth") != std::string::npos;
        if (kills != ((en.shaderFlags & ShaderRecompiler::SHADER_FLAG_PIXEL_KILL) != 0) ||
            depth != ((en.shaderFlags & ShaderRecompiler::SHADER_FLAG_PIXEL_DEPTH) != 0)) {
          s.error = "kill/depth flags";
          continue;
        }
      }
      for (const auto &in : recompiler.vertexInputs)
        s.inputs.push_back({uint8_t(in.usage), uint8_t(in.usageIndex), uint8_t(in.fetchIndex), uint8_t(in.format),
                            uint8_t(in.flags), uint8_t(in.strideDwords), uint16_t(in.offsetDwords)});
      for (const auto &l : recompiler.cbufLiterals)
        s.literals.push_back({l[0], {l[1], l[2], l[3], l[4]}});
      const std::string hlsl = HlslForGlslang(recompiler.out);
      std::vector<uint32_t> raw, spirv;
      std::string err;
      const bool deko3d = !options.deko3dPackage.empty();
      s.pixel = recompiler.isPixelShader;
      if (!Glslang(hlsl, recompiler.isPixelShader, deko3d, raw, err)) {
        s.error = "glslang: " + err;
        continue;
      }
      if (!PostGlslang(raw, spirv, err)) {
        s.error = err;
        continue;
      }
      std::string glsl;
      if (deko3d) {
#if !defined(SHADERKIT_DEKO3D)
        s.error = "this build has no deko3d conversion (SHADERKIT_DEKO3D)";
        continue;
#else
        // SPIRV-Cross, then tools/deko3d_glsl.py's conversion (deko3d_glsl.h), then the frame for the package.
        std::string vulkan;
        if (!deko3d::VulkanGlsl(spirv, vulkan, err) ||
            !deko3d::Convert(deko3d::NormalizeGlslangNames(vulkan), !recompiler.isPixelShader, glsl, err)) {
          s.error = "deko3d: " + err;
          continue;
        }
        // tools/deko3d_shader_package.py: the boolean specialization constants (ids 1000..1255) the shader has.
        static constexpr char kDefine[] = "#define SPIRV_CROSS_CONSTANT_ID_";
        for (size_t at = glsl.find(kDefine); at != std::string::npos; at = glsl.find(kDefine, at + 1)) {
          size_t i = at + sizeof(kDefine) - 1, id = 0, digits = 0;
          for (; i < glsl.size() && glsl[i] >= '0' && glsl[i] <= '9' && digits < 9; ++i, ++digits)
            id = id * 10 + size_t(glsl[i] - '0');
          if (digits && i < glsl.size() && glsl[i] == ' ' && id >= 1000 && id < 1256)
            s.boolMask[(id - 1000) / 32] |= 1u << ((id - 1000) % 32);
        }
        s.glsl.resize(ZSTD_compressBound(glsl.size()));
        const size_t n = ZSTD_compress(s.glsl.data(), s.glsl.size(), glsl.data(), glsl.size(), 9);
        if (ZSTD_isError(n)) {
          s.error = "deko3d: zstd";
          continue;
        }
        s.glsl.resize(n);
        s.glslSize = uint32_t(glsl.size());
#endif
      }
      if (!options.dumpDir.empty()) {
        char stem[64];
        snprintf(stem, sizeof stem, "/%s_%016llX", recompiler.isPixelShader ? "ps" : "vs",
                 static_cast<unsigned long long>(s.hash));
        const std::string base = options.dumpDir + stem;
        if (FILE *f = fopen((base + ".hlsl").c_str(), "wb")) { fwrite(hlsl.data(), 1, hlsl.size(), f); fclose(f); }
        if (FILE *f = fopen((base + ".raw.spv").c_str(), "wb")) { fwrite(raw.data(), 4, raw.size(), f); fclose(f); }
        if (FILE *f = fopen((base + ".spv").c_str(), "wb")) { fwrite(spirv.data(), 4, spirv.size(), f); fclose(f); }
        if (!glsl.empty())
          if (FILE *f = fopen((base + ".glsl").c_str(), "wb")) { fwrite(glsl.data(), 1, glsl.size(), f); fclose(f); }
      }
      if (!smolv::Encode(spirv.data(), spirv.size() * 4, s.smol, smolv::kEncodeFlagStripDebugInfo)) {
        s.error = "smol-v";
        continue;
      }
      progress(kStageTranslate, ++done, shaders.size());
    }
  };
  const unsigned count = std::max(1u, options.threads);
  if (options.parallel) {
    options.parallel(count, [&work](unsigned) { work(); });
  } else {
    std::vector<std::thread> threads;
    for (unsigned t = 1; t < count; ++t)
      threads.emplace_back(work);
    work();
    for (auto &t : threads)
      t.join();
  }
  for (const auto &s : shaders)
    if (!s.error.empty()) {
      char h[32];
      snprintf(h, sizeof h, "%016llX", static_cast<unsigned long long>(s.hash));
      return error = std::string("shader ") + h + ": " + s.error.substr(0, 400), false;
    }

  // 5. The file: entries in hash order (the renderer searches them), as XenosRecomp writes the cache.
  progress(kStageWrite, 0, 1);
  // deko3d: the GLSL package first, so that a cache file always has its package.
  if (!options.deko3dPackage.empty() && !WritePackage(shaders, options.deko3dPackage, error))
    return false;
  std::vector<ShaderCacheEntry> entries;
  std::vector<ShaderVertexInput> inputs;
  std::vector<ShaderLiteral> literals;
  std::vector<uint8_t> blob;
  for (auto &s : shaders) {
    s.entry.spirvOffset = uint32_t(blob.size());
    s.entry.spirvSize = uint32_t(s.smol.size());
    s.entry.vertexInputOffset = uint32_t(inputs.size());
    s.entry.vertexInputCount = uint32_t(s.inputs.size());
    s.entry.literalOffset = uint32_t(literals.size());
    s.entry.literalCount = uint32_t(s.literals.size());
    entries.push_back(s.entry);
    inputs.insert(inputs.end(), s.inputs.begin(), s.inputs.end());
    literals.insert(literals.end(), s.literals.begin(), s.literals.end());
    blob.insert(blob.end(), s.smol.begin(), s.smol.end());
  }
  CacheHeader h{};
  memcpy(h.magic, "MGRSHDR", 8);
  h.format = kFormat;
  h.layout = kShaderCacheLayout;
  h.entryCount = uint32_t(entries.size());
  h.vertexInputCount = uint32_t(inputs.size());
  h.literalCount = uint32_t(literals.size());
  h.entrySize = sizeof(ShaderCacheEntry);
  h.vertexInputSize = sizeof(ShaderVertexInput);
  h.literalSize = sizeof(ShaderLiteral);
  inputs.push_back({});  // the generated cache's extra element
  literals.push_back({});
  std::vector<uint8_t> packed(ZSTD_compressBound(blob.size()));
  const size_t packedSize = ZSTD_compress(packed.data(), packed.size(), blob.data(), blob.size(), 9);
  if (ZSTD_isError(packedSize))
    return error = "zstd", false;
  packed.resize(packedSize);
  h.spirvCompressedSize = packed.size();
  h.spirvDecompressedSize = blob.size();
  h.source = Source(cpkPath);
  std::vector<uint8_t> body;
  auto add = [&body](const void *p, size_t n) {
    body.insert(body.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  };
  add(entries.data(), entries.size() * sizeof(ShaderCacheEntry));
  add(inputs.data(), inputs.size() * sizeof(ShaderVertexInput));
  add(literals.data(), literals.size() * sizeof(ShaderLiteral));
  add(packed.data(), packed.size());
  h.check = XXH3_64bits(body.data(), body.size());
  if (!WriteInPlace(outPath, &h, sizeof h, body, error))
    return false;
  progress(kStageWrite, 1, 1);
  return true;
}

}  // namespace shaderkit
