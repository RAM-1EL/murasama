// Switch 2 port: tools/deko3d_glsl.py's convert() for MGR's game shaders, in C++ (deko3d_glsl.h). Each step below is
// the Python step of the same name, written as plain scans (no std::regex: its recursion on a 200 KB shader would not
// fit a console thread's stack). The output is the Python tool's byte for byte (switch2/shaderkit/deko3d_test.cpp).
#include "deko3d_glsl.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shaderkit::deko3d {
namespace {

struct Unsupported {
  std::string what;
};

constexpr size_t npos = std::string::npos;

bool IsWord(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}
bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
bool IsDigit(char c) {
  return c >= '0' && c <= '9';
}
bool StartsWith(std::string_view s, std::string_view p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}
bool At(const std::string &s, size_t i, std::string_view p) {
  return i <= s.size() && s.size() - i >= p.size() && s.compare(i, p.size(), p) == 0;
}
std::string Strip(std::string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && IsSpace(s[a]))
    ++a;
  while (b > a && IsSpace(s[b - 1]))
    --b;
  return std::string(s.substr(a, b - a));
}
std::string LStrip(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && IsSpace(s[a]))
    ++a;
  return std::string(s.substr(a));
}
// Digits at i: their end, or i when there are none.
size_t Digits(const std::string &s, size_t i) {
  while (i < s.size() && IsDigit(s[i]))
    ++i;
  return i;
}
// A word (\w+) at i: its end, or i when there is none.
size_t Word(const std::string &s, size_t i) {
  while (i < s.size() && IsWord(s[i]))
    ++i;
  return i;
}
// The start of the line after the one i is on (npos at the end).
size_t NextLine(const std::string &s, size_t i) {
  const size_t nl = s.find('\n', i);
  return nl == npos ? npos : nl + 1;
}
// \bword\b at i.
bool WordAt(const std::string &s, size_t i, std::string_view word) {
  return At(s, i, word) && (i == 0 || !IsWord(s[i - 1])) &&
         (i + word.size() == s.size() || !IsWord(s[i + word.size()]));
}
// re.sub(r'\bfrom\b', to, s)
std::string ReplaceWord(const std::string &s, std::string_view from, std::string_view to) {
  std::string out;
  size_t pos = 0;
  for (size_t i = s.find(from); i != npos; i = s.find(from, i + 1)) {
    if (i < pos || !WordAt(s, i, from))
      continue;
    out.append(s, pos, i - pos);
    out.append(to);
    pos = i + from.size();
  }
  out.append(s, pos, npos);
  return out;
}
bool HasWord(const std::string &s, std::string_view word) {
  for (size_t i = s.find(word); i != npos; i = s.find(word, i + 1))
    if (WordAt(s, i, word))
      return true;
  return false;
}

// matching()
size_t Matching(const std::string &text, size_t open, char oc, char cc) {
  int depth = 0;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == oc) {
      ++depth;
    } else if (text[i] == cc) {
      if (--depth == 0)
        return i;
    }
  }
  throw Unsupported{std::string("unbalanced ") + oc + cc + " at " + std::to_string(open)};
}

// strip_nonuniform()
std::string StripNonuniform(const std::string &text) {
  static const std::string key = "nonuniformEXT(";
  std::string out;
  size_t i = 0;
  for (;;) {
    const size_t j = text.find(key, i);
    if (j == npos) {
      out.append(text, i, npos);
      return out;
    }
    out.append(text, i, j - i);
    const size_t close = Matching(text, j + key.size() - 1, '(', ')');
    out += '(';
    out.append(text, j + key.size(), close - (j + key.size()));
    out += ')';
    i = close + 1;
  }
}

// array_index(): (expr, index after ']'), or nothing.
std::optional<std::pair<std::string, size_t>> ArrayIndex(const std::string &text, size_t nameEnd) {
  size_t k = nameEnd;
  while (k < text.size() && text[k] == ' ')
    ++k;
  if (k >= text.size() || text[k] != '[')
    return std::nullopt;
  const size_t close = Matching(text, k, '[', ']');
  return std::make_pair(text.substr(k + 1, close - k - 1), close + 1);
}

// strip_index_mask()
std::string StripIndexMask(const std::string &expr) {
  static constexpr std::string_view mask = "67108863u";
  std::string e = Strip(expr);
  for (int round = 0; round < 4; ++round) {
    while (!e.empty() && e[0] == '(' && Matching(e, 0, '(', ')') == e.size() - 1)
      e = Strip(std::string_view(e).substr(1, e.size() - 2));
    // ^(.*?)\s*&\s*67108863u$
    if (e.size() < mask.size() || e.compare(e.size() - mask.size(), mask.size(), mask) != 0)
      break;
    size_t k = e.size() - mask.size();
    while (k > 0 && IsSpace(e[k - 1]))
      --k;
    if (k == 0 || e[k - 1] != '&')
      break;
    size_t j = k - 1;
    while (j > 0 && IsSpace(e[j - 1]))
      --j;
    std::string left = Strip(std::string_view(e).substr(0, j));
    int depth = 0;
    bool balanced = true;
    for (char c : left) {
      depth += (c == '(' || c == '[');
      depth -= (c == ')' || c == ']');
      if (depth < 0)
        balanced = false;
    }
    if (!balanced || depth != 0)
      break;
    e = std::move(left);
  }
  return e;
}

using Temps = std::unordered_map<std::string, std::string>;

// shared_word_offset(): ^g_UboShared\.v\[(\d+)u?\]\.([xyzw])$ through up to three temporaries.
std::optional<long> SharedWordOffset(const std::string &expr, const Temps &temps) {
  std::string e = StripIndexMask(expr);
  for (int i = 0; i < 3; ++i) {
    const auto it = temps.find(e);
    if (it == temps.end())
      break;
    e = StripIndexMask(it->second);
  }
  static constexpr std::string_view prefix = "g_UboShared.v[";
  if (!StartsWith(e, prefix))
    return std::nullopt;
  size_t i = prefix.size();
  const size_t d = Digits(e, i);
  if (d == i || d - i > 9)
    return std::nullopt;
  const long word = std::stol(e.substr(i, d - i));
  i = d;
  if (i < e.size() && e[i] == 'u')
    ++i;
  if (!At(e, i, "]."))
    return std::nullopt;
  i += 2;
  if (i + 1 != e.size())
    return std::nullopt;
  const char *xyzw = "xyzw";
  const char *c = std::char_traits<char>::find(xyzw, 4, e[i]);
  if (!c)
    return std::nullopt;
  return word * 16 + (c - xyzw) * 4;
}

// The temporaries: re.finditer(r'^\s*uint (_\d+) = ([^;]+);', src, re.M), the last of a name kept.
Temps ReadTemps(const std::string &src) {
  Temps temps;
  for (size_t p = 0; p != npos && p <= src.size();) {
    size_t q = p;
    while (q < src.size() && IsSpace(src[q]))
      ++q;
    if (At(src, q, "uint _")) {
      const size_t d = Digits(src, q + 6);
      if (d > q + 6 && At(src, d, " = ")) {
        const size_t v = d + 3;
        const size_t semi = src.find(';', v);
        if (semi != npos && semi > v) {
          temps[src.substr(q + 5, d - (q + 5))] = Strip(std::string_view(src).substr(v, semi - v));
          p = NextLine(src, semi + 1);
          continue;
        }
      }
    }
    p = NextLine(src, p);
  }
  return temps;
}

const std::map<std::string, std::string> &SamplerOf() {
  static const std::map<std::string, std::string> m = {
      {"texture1D", "sampler1D"},           {"texture2D", "sampler2D"},
      {"texture3D", "sampler3D"},           {"textureCube", "samplerCube"},
      {"texture2DArray", "sampler2DArray"}, {"textureCubeArray", "samplerCubeArray"},
      {"texture2DMS", "sampler2DMS"},       {"texture2DMSArray", "sampler2DMSArray"},
      {"texture1DArray", "sampler1DArray"}, {"utexture2D", "usampler2D"},
      {"itexture2D", "isampler2D"},         {"utexture3D", "usampler3D"},
      {"utexture2DMS", "usampler2DMS"}};
  return m;
}

// The sampler constructor at i (\b(u|i)?sampler(1D|2D|...)\(): the index of its '(' and its name, or npos.
size_t CtorAt(const std::string &text, size_t i, std::string &name) {
  static const std::set<std::string> suffixes = {"1D",        "2D",   "3D",        "Cube",   "2DArray",
                                                 "CubeArray", "2DMS", "2DMSArray", "1DArray"};
  if (i > 0 && IsWord(text[i - 1]))
    return npos;
  size_t j = i;
  if ((text[i] == 'u' || text[i] == 'i') && At(text, i + 1, "sampler"))
    j = i + 1;
  else if (!At(text, i, "sampler"))
    return npos;
  const size_t k = j + 7, m = Word(text, k);
  if (m >= text.size() || text[m] != '(' || !suffixes.count(text.substr(k, m - k)))
    return npos;
  name = text.substr(i, m - i);
  return m;
}

// ^layout\(set = (\d+), binding = (\d+)\) uniform (\w+) (\w+)(\[\d*\])?;\n on the line at p: its type and name.
bool TableDecl(const std::string &t, size_t p, size_t &end, std::string &type, std::string &name) {
  if (!At(t, p, "layout(set = "))
    return false;
  size_t i = p + 13, d = Digits(t, i);
  if (d == i || !At(t, d, ", binding = "))
    return false;
  i = d + 12;
  d = Digits(t, i);
  if (d == i || !At(t, d, ") uniform "))
    return false;
  i = d + 10;
  size_t w = Word(t, i);
  if (w == i || !At(t, w, " "))
    return false;
  type = t.substr(i, w - i);
  i = w + 1;
  w = Word(t, i);
  if (w == i)
    return false;
  name = t.substr(i, w - i);
  i = w;
  if (At(t, i, "[")) {
    i = Digits(t, i + 1);
    if (!At(t, i, "]"))
      return false;
    ++i;
  }
  if (!At(t, i, ";\n"))
    return false;
  end = i + 2;
  return true;
}

std::string ConvertOrThrow(const std::string &src, bool vertex) {
  std::string text;
  text.reserve(src.size() + 1024);
  for (size_t i = 0; i < src.size(); ++i)  // src.replace('\r\n', '\n')
    if (!(src[i] == '\r' && i + 1 < src.size() && src[i + 1] == '\n'))
      text += src[i];

  // Bound textures: (sampler type, texture word, sampler word or -1) -> binding, in the order they were met.
  std::map<std::tuple<std::string, long, long>, int> bindings;
  auto bind = [&](const std::string &stype, long t, long s) -> std::optional<std::string> {
    const auto key = std::make_tuple(stype, t, s);
    auto it = bindings.find(key);
    if (it == bindings.end()) {
      if (bindings.size() >= 32)
        return std::nullopt;
      it = bindings.emplace(key, int(bindings.size())).first;
    }
    return "dk_tex_b" + std::to_string(it->second);
  };
  const Temps temps = ReadTemps(src);

  // ---- texture and sampler tables
  std::map<std::string, std::string> textures;  // name -> sampler type
  std::set<std::string> samplers;
  {
    std::string out;
    size_t p = 0;
    while (p < text.size()) {
      const size_t next = NextLine(text, p);
      size_t end = 0;
      std::string type, name;
      if (TableDecl(text, p, end, type, name)) {
        if (type == "sampler") {
          samplers.insert(name);
        } else if (SamplerOf().count(type)) {
          textures[name] = SamplerOf().at(type);
        } else if (StartsWith(type, "sampler") || StartsWith(type, "image")) {
          throw Unsupported{"combined sampler or image declaration " + type + " " + name};
        } else {
          throw Unsupported{"unknown uniform declaration " + type + " " + name};
        }
      } else {
        out.append(text, p, next == npos ? npos : next - p);
      }
      if (next == npos)
        break;
      p = next;
    }
    text = std::move(out);
  }
  text = StripNonuniform(text);

  if (!textures.empty()) {
    // sampler2D(T[t], S[s]) -> sampler2D(dkh(t, s)), or the bound texture
    std::string out;
    size_t pos = 0;
    for (;;) {
      size_t i = pos, open = npos;
      std::string ctor;
      for (; i < text.size(); ++i)
        if ((text[i] == 's' || text[i] == 'u' || text[i] == 'i') && (open = CtorAt(text, i, ctor)) != npos)
          break;
      if (open == npos) {
        out.append(text, pos, npos);
        break;
      }
      const size_t close = Matching(text, open, '(', ')');
      const std::string inner = text.substr(open + 1, close - open - 1);
      // re.match(r'\s*(\w+)\s*\[', inner)
      size_t a = 0;
      while (a < inner.size() && IsSpace(inner[a]))
        ++a;
      const size_t b = Word(inner, a);
      size_t c = b;
      while (c < inner.size() && IsSpace(inner[c]))
        ++c;
      if (b > a && c < inner.size() && inner[c] == '[' && textures.count(inner.substr(a, b - a))) {
        const std::string head = inner.substr(0, 80);
        const auto t = ArrayIndex(inner, b);
        if (!t)
          throw Unsupported{"texture index not understood: " + head};
        std::string rest = LStrip(std::string_view(inner).substr(t->second));
        if (rest.empty() || rest[0] != ',')
          throw Unsupported{"sampler constructor without a sampler: " + head};
        rest = LStrip(std::string_view(rest).substr(1));
        const size_t sb = Word(rest, 0);
        size_t sc = sb;
        while (sc < rest.size() && IsSpace(rest[sc]))
          ++sc;
        if (sb == 0 || sc >= rest.size() || rest[sc] != '[' || !samplers.count(rest.substr(0, sb)))
          throw Unsupported{"sampler constructor with a non-table sampler: " + head};
        const auto s = ArrayIndex(rest, sb);
        if (!s)
          throw Unsupported{"sampler index not understood: " + head};
        if (!Strip(std::string_view(rest).substr(s->second)).empty())
          throw Unsupported{"unexpected sampler constructor arguments: " + head};
        out.append(text, pos, i - pos);
        std::optional<std::string> var;
        const auto toff = SharedWordOffset(t->first, temps);
        const auto soff = SharedWordOffset(s->first, temps);
        if (toff && soff)
          var = bind(ctor, *toff, *soff);
        out += var ? *var : ctor + "(dkh(" + t->first + ", " + s->first + "))";
      } else {
        out.append(text, pos, close + 1 - pos);
      }
      pos = close + 1;
    }
    text = std::move(out);

    // T[t] used alone (texelFetch, textureSize, textureQueryLevels) -> the bound texture, or sampler2D(uvec2(t, 0u))
    out.clear();
    pos = 0;
    for (;;) {
      size_t i = pos, end = npos;
      std::string name;
      for (; i < text.size(); ++i) {
        if (!IsWord(text[i]) || (i > 0 && IsWord(text[i - 1])))
          continue;
        end = Word(text, i);
        name = text.substr(i, end - i);
        if (textures.count(name))
          break;
        i = end - 1;
        end = npos;
      }
      if (end == npos) {
        out.append(text, pos, npos);
        break;
      }
      const auto idx = ArrayIndex(text, end);
      if (!idx)
        throw Unsupported{"texture table " + name + " used without an index"};
      out.append(text, pos, i - pos);
      std::optional<std::string> var;
      if (const auto toff = SharedWordOffset(idx->first, temps))
        var = bind(textures[name], *toff, -1);
      out += var ? *var : textures[name] + "(uvec2(uint(" + StripIndexMask(idx->first) + "), 0u))";
      pos = idx->second;
    }
    text = std::move(out);
  }
  for (const std::string &s : samplers)
    if (HasWord(text, s))
      throw Unsupported{"sampler table " + s + " used outside a sampler constructor"};

  // ---- push constants: none in MGR's game shaders (the Python tool makes them a std140 UBO)
  if (text.find("push_constant") != npos)
    throw Unsupported{"push constants (not carried over from tools/deko3d_glsl.py)"};

  // ---- constant buffers: layout(set = S, binding = 0, std140) uniform -> layout(binding = UBO_MAP[S], std140) uniform
  {
    static const std::map<long, int> uboMap = {{5, 0}, {6, 1}, {7, 2}};
    std::string out;
    size_t pos = 0;
    for (size_t f = text.find("layout(set = "); f != npos; f = text.find("layout(set = ", f + 1)) {
      if (f < pos)
        continue;
      size_t i = f + 13, d = Digits(text, i);
      if (d == i || d - i > 9 || !At(text, d, ", binding = "))
        continue;
      const long set = std::stol(text.substr(i, d - i));
      i = d + 12;
      d = Digits(text, i);
      if (d == i || d - i > 9 || !At(text, d, ", std140) uniform"))
        continue;
      const long binding = std::stol(text.substr(i, d - i));
      if (binding != 0 || !uboMap.count(set))
        throw Unsupported{"constant buffer at set " + std::to_string(set) + " binding " + std::to_string(binding) +
                          " has no UBO binding (--ubo-map)"};
      out.append(text, pos, f - pos);
      out += "layout(binding = " + std::to_string(uboMap.at(set)) + ", std140) uniform";
      pos = d + 17;
    }
    out.append(text, pos, npos);
    text = std::move(out);
  }

  // ---- a constant buffer vector's component chosen at run time: never in MGR's game shaders (dk_pick in Python)
  {
    // uniform \w+\n\{\n\s*(u?vec4|ivec4) v\[\d+\];\n\} (\w+);
    std::set<std::string> blocks;
    for (size_t f = text.find("uniform "); f != npos; f = text.find("uniform ", f + 1)) {
      size_t i = Word(text, f + 8);
      if (i == f + 8 || !At(text, i, "\n{\n"))
        continue;
      i += 3;
      while (i < text.size() && IsSpace(text[i]))
        ++i;
      if (At(text, i, "uvec4 v[") || At(text, i, "ivec4 v["))
        i += 8;
      else if (At(text, i, "vec4 v["))
        i += 7;
      else
        continue;
      const size_t d = Digits(text, i);
      if (d == i || !At(text, d, "];\n} "))
        continue;
      i = d + 5;
      const size_t w = Word(text, i);
      if (w == i || !At(text, w, ";"))
        continue;
      blocks.insert(text.substr(i, w - i));
    }
    for (const std::string &block : blocks) {
      const std::string key = block + ".v[";
      for (size_t f = text.find(key); f != npos; f = text.find(key, f + 1)) {
        if (f > 0 && IsWord(text[f - 1]))
          continue;
        const size_t firstClose = Matching(text, f + key.size() - 1, '[', ']');
        const size_t k = firstClose + 1;
        if (k < text.size() && text[k] == '[') {
          const size_t secondClose = Matching(text, k, '[', ']');
          const std::string comp = Strip(std::string_view(text).substr(k + 1, secondClose - k - 1));
          size_t d = Digits(comp, 0);
          if (d < comp.size() && comp[d] == 'u')
            ++d;
          if (comp.empty() || !IsDigit(comp[0]) || d != comp.size())
            throw Unsupported{"constant buffer component chosen at run time (dk_pick, not carried over)"};
        }
        f = firstClose;
      }
    }
  }

  // ---- storage buffers: none in MGR's game shaders
  if (text.find("std430)") != npos)
    throw Unsupported{"storage buffers (not carried over from tools/deko3d_glsl.py)"};

  // ---- specialization constants: ^layout\(constant_id = (\d+)\) const (\w+) (\w+) = ([^;]+);
  {
    std::string out;
    size_t pos = 0;
    for (size_t p = 0; p != npos && p < text.size(); p = NextLine(text, p)) {
      if (p < pos || !At(text, p, "layout(constant_id = "))
        continue;
      size_t i = p + 21;
      const size_t d = Digits(text, i);
      if (d == i || !At(text, d, ") const "))
        continue;
      const std::string id = text.substr(i, d - i);
      i = d + 8;
      size_t w = Word(text, i);
      if (w == i || !At(text, w, " "))
        continue;
      const std::string type = text.substr(i, w - i);
      i = w + 1;
      w = Word(text, i);
      if (w == i || !At(text, w, " = "))
        continue;
      const std::string name = text.substr(i, w - i);
      i = w + 3;
      const size_t semi = text.find(';', i);
      if (semi == npos || semi == i)
        continue;
      const std::string value = text.substr(i, semi - i);
      out.append(text, pos, p - pos);
      out += "#ifndef SPIRV_CROSS_CONSTANT_ID_" + id + "\n#define SPIRV_CROSS_CONSTANT_ID_" + id + " " + value +
             "\n#endif\nconst " + type + " " + name + " = SPIRV_CROSS_CONSTANT_ID_" + id + ";";
      pos = semi + 1;
      p = semi;  // the next line start after the match
    }
    out.append(text, pos, npos);
    text = std::move(out);
  }

  // ---- builtins
  text = ReplaceWord(text, "gl_VertexIndex", "gl_VertexID");
  text = ReplaceWord(text, "gl_InstanceIndex", "gl_InstanceID");
  for (const char *bad : {"gl_BaseInstance", "gl_BaseVertex", "subpassInput", "spirv_instruction", "buffer_reference",
                          "push_constant", "layout(set =", "GL_EXT_buffer_reference", "gl_DrawID"})
    if (text.find(bad) != npos)
      throw Unsupported{std::string(bad) + " remains"};

  // ---- vertex inputs: ^layout\(location = (\d+)\) in (\w+) (\w+)(\[\d+\])?; renumbered 0..15 in order
  std::vector<long> vin;
  if (vertex) {
    struct In {
      size_t start, end;
      long location;
      std::string type, name;
    };
    std::vector<In> ins;
    for (size_t p = 0; p != npos && p < text.size(); p = NextLine(text, p)) {
      if (!At(text, p, "layout(location = "))
        continue;
      size_t i = p + 18;
      const size_t d = Digits(text, i);
      if (d == i || d - i > 9 || !At(text, d, ") in "))
        continue;
      In in{p, 0, std::stol(text.substr(i, d - i)), {}, {}};
      i = d + 5;
      size_t w = Word(text, i);
      if (w == i || !At(text, w, " "))
        continue;
      in.type = text.substr(i, w - i);
      i = w + 1;
      w = Word(text, i);
      if (w == i)
        continue;
      in.name = text.substr(i, w - i);
      i = w;
      if (At(text, i, "[")) {
        const size_t e = Digits(text, i + 1);
        if (e > i + 1 && At(text, e, "];"))
          throw Unsupported{"vertex input array"};
        continue;
      }
      if (!At(text, i, ";"))
        continue;
      in.end = i + 1;
      ins.push_back(std::move(in));
    }
    for (const In &in : ins)
      vin.push_back(in.location);
    std::sort(vin.begin(), vin.end());
    if (vin.size() > 16)
      throw Unsupported{std::to_string(vin.size()) + " vertex inputs"};
    std::map<long, size_t> newOf;
    for (size_t k = 0; k < vin.size(); ++k)
      newOf[vin[k]] = k;
    std::string out;
    size_t pos = 0;
    for (const In &in : ins) {
      out.append(text, pos, in.start - pos);
      out += "layout(location = " + std::to_string(newOf[in.location]) + ") in " + in.type + " " + in.name + ";";
      pos = in.end;
    }
    out.append(text, pos, npos);
    text = std::move(out);
  }

  // ---- what the back end binds for this shader (the banjo-dk line)
  uint64_t uboMask = 0;
  for (size_t f = text.find("layout("); f != npos; f = text.find("layout(", f + 1)) {
    // layout\((?:std140, )?binding = (\d+)(?:, std140)?\) uniform
    size_t i = f + 7;
    if (At(text, i, "std140, "))
      i += 8;
    if (!At(text, i, "binding = "))
      continue;
    i += 10;
    const size_t d = Digits(text, i);
    if (d == i || d - i > 2)
      continue;
    const long binding = std::stol(text.substr(i, d - i));
    i = d;
    if (At(text, i, ", std140"))
      i += 8;
    if (!At(text, i, ") uniform"))
      continue;
    if (binding >= 64)
      throw Unsupported{"constant buffer binding " + std::to_string(binding)};
    uboMask |= uint64_t(1) << binding;
  }
  const bool bindless =
      !textures.empty() && (text.find("dkh(") != npos || text.find("uvec2(uint(") != npos);
  char head[96];
  std::snprintf(head, sizeof(head), "// banjo-dk ubo=0x%llx ssbo=0x0 tex=%d", static_cast<unsigned long long>(uboMask),
                bindless ? 1 : 0);
  std::string meta = head;
  if (!vin.empty()) {
    meta += " vin=";
    for (size_t k = 0; k < vin.size(); ++k)
      meta += (k ? "," : "") + std::to_string(vin[k]);
  }
  std::vector<std::pair<int, std::tuple<std::string, long, long>>> byBinding;
  for (const auto &[key, k] : bindings)
    byBinding.emplace_back(k, key);
  std::sort(byBinding.begin(), byBinding.end(),
            [](const auto &x, const auto &y) { return x.first < y.first; });
  if (!byBinding.empty()) {
    meta += " texb=";
    for (size_t k = 0; k < byBinding.size(); ++k) {
      const auto &[stype, t, s] = byBinding[k].second;
      meta += (k ? "," : "") + std::to_string(byBinding[k].first) + ":" + std::to_string(t) + ":" +
              std::to_string(s < 0 ? 65535 : s);
    }
  }

  // ---- extensions
  std::vector<std::string> lines;
  for (size_t p = 0;;) {
    const size_t nl = text.find('\n', p);
    lines.push_back(text.substr(p, nl == npos ? npos : nl - p));
    if (nl == npos)
      break;
    p = nl + 1;
  }
  static const char *dropped[] = {"GL_EXT_nonuniform_qualifier", "GL_EXT_samplerless_texture_functions",
                                  "GL_EXT_spirv_intrinsics", "GL_EXT_scalar_block_layout"};
  lines.erase(std::remove_if(lines.begin(), lines.end(),
                             [](const std::string &l) {
                               for (const char *e : dropped)
                                 if (StartsWith(l, std::string("#extension ") + e))
                                   return true;
                               return false;
                             }),
              lines.end());
  if (lines.empty() || !StartsWith(lines[0], "#version"))
    throw Unsupported{"no #version line"};
  std::vector<std::string> extra = {meta};
  if (bindless) {
    extra.push_back("#extension GL_ARB_bindless_texture : require");
    extra.push_back("#define dkh(t, s) uvec2((uint(t) & 0xFFFFFu) | (uint(s) & 0xFFF00000u), 0u)");
  }
  for (const auto &[k, key] : byBinding)
    extra.push_back("layout(binding = " + std::to_string(k) + ") uniform " + std::get<0>(key) + " dk_tex_b" +
                    std::to_string(k) + ";");
  lines.insert(lines.begin() + 1, extra.begin(), extra.end());
  std::string out;
  out.reserve(text.size() + 512);
  for (size_t k = 0; k < lines.size(); ++k) {
    if (k)
      out += '\n';
    out += lines[k];
  }
  return out;
}

}  // namespace

std::string NormalizeGlslangNames(const std::string &text) {
  // re.findall(r'\b(g_Ubo\w+?)_1\b'): whole words g_UboX_1.
  std::set<std::string> names;
  for (size_t f = text.find("g_Ubo"); f != npos; f = text.find("g_Ubo", f + 1)) {
    if (f > 0 && IsWord(text[f - 1]))
      continue;
    const size_t end = Word(text, f);
    if (end - f >= 8 && text.compare(end - 2, 2, "_1") == 0)
      names.insert(text.substr(f, end - f - 2));
  }
  std::string t = text;
  for (const std::string &n : names) {
    // uniform g_UboX\n -> uniform type_g_UboX\n, then g_UboX_1 -> g_UboX
    const std::string from = "uniform " + n + "\n", to = "uniform type_" + n + "\n";
    std::string out;
    size_t pos = 0;
    for (size_t f = t.find(from); f != npos; f = t.find(from, pos)) {
      out.append(t, pos, f - pos);
      out += to;
      pos = f + from.size();
    }
    out.append(t, pos, npos);
    t = ReplaceWord(out, n + "_1", n);
  }
  return t;
}

bool Convert(const std::string &src, bool vertex, std::string &out, std::string &error) {
  try {
    out = ConvertOrThrow(src, vertex);
    return true;
  } catch (const Unsupported &e) {
    error = e.what;
    return false;
  }
}

}  // namespace shaderkit::deko3d
