/**
 * @file        ui/windowed_app_main_switch.cpp
 * @brief       Entry point for windowed applications on Nintendo Switch
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/ui/switch_boot_mark.h>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>

#include <cstdio>

#include <rex/cvar.h>
#include <rex/platform.h>
#include <rex/logging.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_switch.h>

// Only the syscall header: switch.h drags typedefs that collide with rex.
extern "C" {
#include <switch/types.h>
// libnx runtime internals used for the exit below.
extern u32 __nx_applet_exit_mode;
NX_NORETURN void __libnx_exit(int rc);
}

namespace {

// Returning from main is not a clean exit for this runtime on Switch. libnx
// never runs .fini_array, so static destructors do not run, and any thread
// owned by a global object (the TimerQueue dispatcher, and in a title the
// guest, GPU and audio threads) outlives the NRO. hbloader then loads hbmenu
// into the same process while those threads still own stacks aliased out of
// the heap, and hbmenu data-aborts on the first heap page it touches (seen on
// console with uiprobe; the Atmosphere report showed the TimerQueue thread
// still waiting in TimerThreadMain). The process has to end instead, which
// takes every thread down with it.
//
// Ending it directly is not right either: svcExitProcess, with or without
// __appExit first, is reported by the system as "closed because an error
// occurred", with no crash report (seen on console). An application must ask
// the system to close it. libnx does that when __nx_applet_exit_mode is 1: its
// applet cleanup installs _appletExitProcess as the exit function, which sends
// ISelfController::Exit and sleeps until the system terminates the process
// (read from libnx's _appletCleanup in the linked binary). __libnx_exit runs
// that path after closing the services, without returning to hbloader.
[[noreturn]] void ExitProcess(int result) {
  REXLOG_INFO("Switch: exiting process ({})", result);
  rex::FlushLogging();
  std::fflush(nullptr);
  // Switch 2 too: the homebrew runs inside the game process kaiHEN lends it, and hbloader would load the menu, and
  // the next launch, into that same process. The GPU session (OunceVK's nvservices, delegated once by the VI2
  // layer's root) then survives the program: on the console, every launch that followed a launch which had left
  // with Vulkan up died while starting the renderer, and every launch that followed a crash (a new process) worked.
  // Ending the process gives the next launch a clean one; the console returns to the HOME Menu.
  REX_BOOT_MARK("exit (the application closes: back to the HOME Menu)");
  __nx_applet_exit_mode = 1;
  __libnx_exit(result);
}

}  // namespace

#if REX_PLATFORM_SWITCH2
#include <sys/stat.h>
// OunceVK (Mesa) keeps compiled shaders in /config/ouncevk/shader-cache, one 256 MB file shared by every homebrew
// built on the same OunceVK: MGR's shaders and Trishula's evicted each other, so shaders were compiled again while
// playing (the hitches). MGR's own cache instead, next to the NRO (cache/ouncevk/), up to 1 GB. On the SD card only.
static void UseOwnShaderCache(const char* argv0) {
  if (!argv0 || std::getenv("MESA_SHADER_CACHE_DIR")) return;
  std::string dir(argv0);
  if (dir.rfind("sdmc:", 0) == 0) dir.erase(0, 5);
  const size_t slash = dir.find_last_of('/');
  if (slash == std::string::npos || dir.rfind("/switch/", 0) != 0) return;
  dir.resize(slash);
  mkdir((dir + "/cache").c_str(), 0777);
  dir += "/cache/ouncevk";
  mkdir(dir.c_str(), 0777);
  setenv("MESA_SHADER_CACHE_DIR", dir.c_str(), 1);
  setenv("MESA_SHADER_CACHE_MAX_SIZE", "1G", 0);
}
#endif

int main(int argc, char* argv[]) {
  REX_BOOT_MARK("main");
#if REX_PLATFORM_SWITCH2
  UseOwnShaderCache(argc > 0 ? argv[0] : nullptr);
  if (const char* dir = std::getenv("MESA_SHADER_CACHE_DIR")) {
    std::string mark = std::string("shader cache: ") + dir;
    REX_BOOT_MARK(mark.c_str());
  }
#endif
  auto remaining = rex::cvar::Init(argc, argv);
  rex::cvar::ApplyEnvironment();
  REX_BOOT_MARK("cvars read");
  rex::InitLoggingEarly();
  REX_BOOT_MARK("early logging");

  int result;
  {
    rex::ui::SwitchWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      ExitProcess(EXIT_FAILURE);
    }
    REX_BOOT_MARK("app context (applet) ready");

    std::unique_ptr<rex::ui::WindowedApp> app = rex::ui::GetWindowedAppCreator()(app_context);

    // Match remaining positional args to the app's expected options.
    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    REX_BOOT_MARK("app created; OnInitialize");
    const bool initialized = app->OnInitialize();
    REX_BOOT_MARK(initialized ? "OnInitialize done; main loop" : "OnInitialize FAILED");
    if (!initialized) {
      REXLOG_ERROR("Switch: app initialization failed");
    }
    result = initialized ? app_context.RunMainMessageLoop() : EXIT_FAILURE;

    app->InvokeOnDestroy();
  }
  ExitProcess(result);
}
