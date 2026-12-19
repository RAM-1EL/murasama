// Host test of shaderkit: the console's shader cache built on the PC, with per-shader dumps to compare against the
// glslangValidator chain (switch2/glslang-test).
//   shaderkit_host <game_root> <out.bin> [dump dir] [threads] [deko3d package]
// (a dump dir of "-" dumps nothing; with a package path, the drako3d build's shaders: Options::deko3dPackage)
#include "shaderkit.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <game_root> <out.bin> [dump dir] [threads] [deko3d package]\n", argv[0]);
    return 1;
  }
  shaderkit::Options options;
  if (argc > 3 && std::string(argv[3]) != "-")
    options.dumpDir = argv[3];
  if (argc > 5)
    options.deko3dPackage = argv[5];
  options.threads = argc > 4 ? unsigned(atoi(argv[4])) : std::thread::hardware_concurrency();
  int last = -1;
  std::string error;
  const bool ok = shaderkit::Build(argv[1], argv[2], shaderkit::CommonHlsl(), options,
                                   [&](int stage, size_t done, size_t total) {
                                     const int pct = int(total ? done * 100 / total : 0) + stage * 1000;
                                     if (pct / 10 != last / 10) {
                                       last = pct;
                                       fprintf(stderr, "stage %d: %zu / %zu\n", stage, done, total);
                                     }
                                   },
                                   error);
  if (!ok) {
    fprintf(stderr, "shaderkit: %s\n", error.c_str());
    return 2;
  }
  fprintf(stderr, "shaderkit: %s written\n", argv[2]);
  return 0;
}
