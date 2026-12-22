# Murasama

<img src="switch2/icon.jpg" width="160" align="right" alt="Murasama's icon: the kanji 斬 cut by a blade">

**Metal Gear Rising: Revengeance (Xbox 360) on the Nintendo Switch 2**, as a homebrew for
[kaiHEN](https://github.com/ouncebrew/kaihen). Murasama is a Switch 2 port of
[mgr-nx-deko](https://github.com/tuancapoo/mgr-nx-deko), the static recompilation of the Xbox 360 game built with
[ReXGlue](https://github.com/rexglue/rexglue-sdk). Its renderer draws through **drako3d** (the Switch 2 version of
deko3d, the Switch homebrew's low-level graphics API; Murasama's drako3d renderer is by Pyro1992) or through OunceVK
(Vulkan), and its files stay on the SD card.

It is not an emulator: the game's PowerPC program was translated to C++ ahead of time and compiled for the console.

**No game content is included.** The release NROs hold that translated program, but none of the game's files: no
models, textures, sounds, videos or shaders. You need your own copy of the game for the Xbox 360. At the first start,
Murasama translates the game's shaders on the console from your own files.

> **Experimental software. Use it at your own risk.** Running homebrew on the Switch 2 through kaiHEN is unofficial
> and carries risks, up to bricking the console. Murasama is checked to write only to the SD card, never to the
> console's storage, but it comes with no warranty of any kind (see [LICENSE](LICENSE)).

## Builds

| NRO | Branch | |
|---|---|---|
| `murasama.nro` | `main` | The game as on the disc (version 0.0.0.4) |
| `murasama-dlc.nro` | `dlc` | The game's code with the title update 0.0.4.4, and the DLC (Jetstream Sam, Blade Wolf and the other add-ons) if you add them |

Each keeps its own saves; the DLC build starts from a copy of the base build's at its first start.

### drako3d and Vulkan

Since 1.1.0, `murasama.nro` and `murasama-dlc.nro` draw through the renderer Pyro1992 wrote for Murasama
on **drako3d**, the Switch 2 version of deko3d (the Switch homebrew's low-level graphics API): the game talks to the
GPU directly instead of through the general-purpose Vulkan driver. It is the recommended build: smoother and with less input lag (see Status).

`murasama-vulkan.nro` and `murasama-dlc-vulkan.nro` are the same games drawn through **Vulkan**, exactly as in 1.0.0.
drako3d is new and has been tested on one console only: if it misbehaves on yours (wrong graphics, crashes), play the
Vulkan NROs and report the problem with your `logs/` folder.

**Switching between them:**
- **Your saves stay**: both read the same saves (`mgr/`, or `mgr-dlc/` for the DLC build), whichever NRO you start.
- **Each one has its own shaders.** The first time you start one, it makes them: about a minute behind a progress
  screen, then a few moments of stutter while you play, the first time each effect is seen. They are kept on the SD
  card, so it happens once for each build: after that, switching back and forth costs nothing.

## Status

- **A steady 60 FPS about 95 % of the time**, in handheld mode, rendered at 720p and upscaled to 1080p by FSR 1.
  Only truly huge Blade Mode cuts (dozens of pieces at once) bring a few dropped frames, and only for a moment.
- **drako3d against Vulkan**, same scenes on the same console: the GPU takes about half the time and is never waited
  for, fewer frames miss the screen's refresh (15 % against 24 %, and 15 % against 36 % in a heavy fight of the
  DLC build), and the input reaches the screen sooner (19-20 ms against 23-30 ms). The worst drops are the game's own
  work (physics, cuts), the same in both.
- **First start: about a minute** behind a progress screen, while the shaders are translated
  (`cache/`, made once). Then, while you play the first few times, a moment of dropped frames the first time an
  effect is seen, while the console compiles it; the result is kept for the next starts (`deko3d_shaders.bin`, or
  `renut_pipelines.bin` for the Vulkan NROs).
- Tested on one console, base game and DLC. A rare crash at launch remains: start the game again.

Problems: please report them with the `logs/` folder of the game's SD folder.

## What you need

- A Switch 2 running kaiHEN, and hbmenu (hold R while starting a game).
- Your own **Metal Gear Rising: Revengeance** for the Xbox 360, **USA / Europe** (title 4B4E080A), extracted: the
  folder with `default.xex` and `media/`. Other versions are not supported.
- About 8 GB free on the SD card (10 GB with the DLC).
- For the DLC build: your own title update 0.0.4.4 package and, if you have them, your own DLC packages (from your
  Xbox 360), plus Python 3 on a PC to prepare them.

## Installing

1. Make a folder `sdmc:/switch/murasama/` and copy `murasama.nro` into it.
2. Copy your extracted game into it as `game_root/`: `sdmc:/switch/murasama/game_root/default.xex`,
   `.../game_root/media/data000.cpk`, and so on.
3. Start hbmenu (hold R while starting a game) and open **Murasama**. The first start translates the shaders
   (about a minute, once).

### The DLC build

1. Copy `murasama-dlc.nro` into the same folder.
2. Extract your title update package next to `game_root/`, as `update/`:

   ```
   python3 tools/stfs_extract.py <title update package> update
   ```

   It should give `update/default.xexp` and `update/patch_data/`.
3. Optional, your DLC packages (2 GB): lay them out on the PC as the folder the DLC build reads, then copy it as
   `sdmc:/switch/murasama/mgr-dlc/`:

   ```
   python3 tools/mgr_dlc_card.py <folder with your DLC packages> mgr-dlc
   ```

The title update and the DLC add no shader: both builds use the same translated shaders in `cache/`.

```
sdmc:/switch/murasama/
├── murasama.nro
├── murasama-dlc.nro
├── murasama-vulkan.nro, murasama-dlc-vulkan.nro   optional
├── game_root/        your game (default.xex, media/)
├── update/           your title update (default.xexp, patch_data/), DLC build only
├── mgr/              saves of murasama.nro (made by the game)
├── mgr-dlc/          saves and DLC of murasama-dlc.nro
├── cache/            the translated shaders (made at the first start)
├── deko3d_shaders.bin   the compiled shaders (drako3d, filled while you play)
└── logs/
```

### Saves from or to the PC version

`tools/mgr_save.py` converts saves between the PC (Steam) version and the Xbox 360 format Murasama uses, both ways.
Neither format is encrypted. The console saves are `GameData_00` to `GameData_02` in
`mgr/<profile>/4B4E080A/00000001/` (or `mgr-dlc/...` for the DLC build).

```
python3 tools/mgr_save.py to-console MGR.sav <folder> --slot 0 --out-slot 2
python3 tools/mgr_save.py to-pc GameData_02 MGR.sav MGR-new.sav --slot 0
```

`to-console` writes slot 0 of `MGR.sav` as `<folder>/GameData_02`. `to-pc` writes a new copy of an existing PC
`MGR.sav` with the console save in slot 0: the PC keeps a few things the Xbox 360 save has no room for (records of its
extra chapters, keyboard bindings), which come from the PC file. The tool never overwrites a file: keep a backup of
your saves anyway.

### Settings

Everything is set for the best result: no settings file is needed. `sdmc:/switch/murasama/mgr.toml` can change:

| Setting | Default | |
|---|---|---|
| `sa2_render_height_handheld`, `sa2_render_height_docked` | `720` | Internal resolution (`1080` costs frames in heavy scenes, more so with Vulkan) |
| `renut_fsr` | `true` | FSR 1 upscaling to the screen |
| `audio_mute` | `false` | |

## Building

On Linux (WSL works): ounce-devkit (devkitA64, libounce, the Switch 2
portlibs), clang 20, CMake, Ninja, Python 3, and your own copy of the game for the code generator.

```
GAME_DIR=/path/to/your/game switch2/setup.sh          # code generation from your default.xex (about 15 min)
switch2/shaderkit/build.sh fetch && switch2/shaderkit/build.sh switch2
export DEVKITPRO=/opt/devkitpro REXSDK_DIR=$PWD/sdk
cmake -S app -B out/nx2 -G Ninja -DCMAKE_BUILD_TYPE=Release -DREXSDK_DIR=$PWD/sdk -DREXGLUE_BUILD_HOST_TOOLS=OFF \
      -DCMAKE_TOOLCHAIN_FILE=$PWD/switch2/cmake/switch2-devkitA64.cmake -DMGR_SD_SHADERS=ON
ninja -C out/nx2 sa2
switch2/check-elf.sh out/nx2/sa2      # switch2/nand-guard.sh (no system storage access), no cntvct_el0
```

`MGR_SD_SHADERS=ON` is the release scheme (shaders translated on the console, `switch2/shaderkit/`). Without it,
the build embeds the shaders made on the PC by `switch2/host_shaders.sh` (setup.sh runs it): such an NRO holds game
data and is for your own use only. The release NROs are also built with a profile of the game (`-DMGR_PGO=use`,
`switch2/pgo_merge.sh`), for a few more FPS. The DLC build (`dlc` branch) adds the title update's code generation:
see `tu-port/`.

### drako3d build

`-DMGR_DRAKO3D=ON` (the release NROs) draws through plume's deko3d back end on **drako3d** (libounce's deko3d API
for the Switch 2 GPU) instead of OunceVK. Shaders are compiled on the console by libounce's **uam2rt** (glslang to
SPIR-V to DKSH), the host shaders on the PC by `uam2`. FSR 1 works there too, in full precision (EASU, then RCAS).

```
switch2/drako3d_shaders.sh --tools    # SPIRV-Cross (PC and console), the console's glslang
export DEVKITPRO=/opt/devkitpro REXSDK_DIR=$PWD/sdk
cmake -S app -B out/nx2-drako3d -G Ninja -DCMAKE_BUILD_TYPE=Release -DREXSDK_DIR=$PWD/sdk -DREXGLUE_BUILD_HOST_TOOLS=OFF \
      -DCMAKE_TOOLCHAIN_FILE=$PWD/switch2/cmake/switch2-devkitA64.cmake -DMGR_DRAKO3D=ON -DMGR_SD_SHADERS=ON
ninja -C out/nx2-drako3d sa2
```

Since 1.1.1 the release NROs use drako3d 0.5.1 with `switch2/drako/drako3d-queue-memory.patch`: without it, drako3d can
close the game in heavy scenes (`DkResult_OutOfMemory`, its queue running out of command memory). Apply it to drako3d's
sources (`git apply`) before building and installing it.

It needs ounce-devkit's `libdrako3d.a`, `libuam2rt.a` and `uam2` (`-DBANJO_DEKO3D_UAM=...` if it is elsewhere than
`$DEVKITPRO/tools/bin`). With `MGR_SD_SHADERS=ON` the console also makes the GLSL uam2rt compiles, at the first start
(`cache/deko3d_glsl.bin`): SPIRV-Cross, then a C++ port of `tools/deko3d_glsl.py` (`switch2/shaderkit/deko3d_glsl.cpp`;
`switch2/shaderkit/build.sh deko3d-test` checks it against the Python tool). Without it, `switch2/drako3d_shaders.sh`
(no option) makes that package on the PC and the NRO embeds it: game data, for your own use only.

## Credits

- **[mgr-nx-deko](https://github.com/tuancapoo/mgr-nx-deko)** by tuancapoo — the Switch port Murasama is built on.
- **Pyro1992** — the drako3d renderer and its FSR 1. A big thank-you to him: his renderer halved the GPU time and
  made Murasama smoother. This release is dedicated to him.
- **[drako3d](https://github.com/ouncebrew/drako3d)** and **[uam2](https://github.com/ouncebrew/uam2)** by fincs and
  PalindromicBreadLoaf — deko3d and its shader compiler for the Switch 2.
- **[sa2-nx](https://github.com/chanseyisthebest/sa2-nx)** — the Switch port mgr-nx-deko is built on.
- **[ReXGlue](https://github.com/rexglue/rexglue-sdk)** — the static recompiler and runtime.
- **[Renut](https://github.com/masterspike52/reNut)**, **[plume](https://github.com/renderbag/plume)** — the
  renderer and its graphics abstraction.
- **[XenosRecomp](https://github.com/hedge-dev/XenosRecomp)** (reblue fork),
  **[glslang](https://github.com/KhronosGroup/glslang)**, **[SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools)**,
  **[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross)** — the shader translation, on the console.
- **[kaiHEN](https://github.com/ouncebrew/kaihen)** and ounce-devkit — homebrew on the Switch 2.
- Icon: the kanji 斬 in the Yuji Boku font (SIL Open Font License).
- The libraries listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

The Switch 2 port was written by RAMIEL with Claude (Anthropic).

## Legal

No affiliation with Konami, PlatinumGames, Microsoft or Nintendo. "Metal Gear Rising: Revengeance" is a trademark of
Konami Digital Entertainment, as is the cover art in `app/icon_mgr.jpg` (from mgr-nx-deko). Users must provide their
own legally obtained copy of the game. Running homebrew requires custom firmware, which violates Nintendo's terms of
service and can get a console banned.

Licensed under the GNU GPL v3 (see [LICENSE](LICENSE)), as the port it derives from.
