// Metal Gear Rising: Revengeance (Xbox 360): application entry point, stage 1 (PC, the SDK's emulated Xenos GPU).
//
// The project is still named "sa2" for the generated files (tools/codegen.ps1 and generated/rexglue.cmake use that
// prefix); the app class below is the only code of this port so far. Game-specific hooks (Direct3D, hot functions)
// come after the first boot, each with its evidence.

#include "generated/default/sa2_init.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <system_error>
#include <functional>
#include <chrono>
#include <thread>
#include <optional>
#include <stdexcept>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>
#include <rex/ui/keybinds.h>
#include <rex/input/input_system.h>
#include <rex/system/xthread.h>

#if defined(__SWITCH2__)
extern "C" int __system_argc;  // libounce: argv[0] gives the NRO's folder (the log names mgr.toml's test)
extern "C" char** __system_argv;
#endif
#include "mgr_missing_functions.h"
#include "sa2_pgo.h"  // Switch 2 (2026-12-15): MGR_PGO=generate saves its branch counts (nothing otherwise)

#if defined(MGR_NATIVE_RENDERER) || defined(MGR_RENUT_RENDERER)
#include "cpu/sa2_enhancements.h"
#include "me/sa2_render_mode.h"
#endif

REXCVAR_DEFINE_BOOL(mgr_shared_input, true, "MGR input",
                    "Route all controllers to player 1 for MGR's single signed-in profile")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(MGR_RENUT_RENDERER)
#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/overlay/app_integration.h"
#include "renut_engine/gpu/banjo_renut_capture.h"
#include "sa2_capture.h"
#endif

#if defined(MGR_NATIVE_RENDERER)
#include "cpu/sa2_enhancements.h"
#include "me/me_native_system.h"
#include "sa2_capture.h"
#include "me/me_startup_prewarm.h"
#include <imgui.h>

REXCVAR_DECLARE(bool, mgr_native_reuse_scratch);
REXCVAR_DECLARE(bool, mgr_wwise_native_dsp);
REXCVAR_DEFINE_BOOL(mgr_startup_prewarm, true, "MGR cache",
                    "Show graphics preparation progress and finish prewarming before starting the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
class MgrPrewarmDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit MgrPrewarmDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}
  void OnDraw(ImGuiIO& io) override {
    const auto progress = me::native::startup::Read();
    const double now = ImGui::GetTime();
    if (started_ < 0) started_ = now;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.025f, 0.045f, 0.065f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##mgr-prewarm", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs);
    const float width = io.DisplaySize.x * 0.76f;
    ImGui::SetCursorPos(ImVec2(io.DisplaySize.x * 0.12f, io.DisplaySize.y * 0.34f));
    ImGui::BeginGroup();
    ImGui::TextColored(ImVec4(0.2f, 0.85f, 0.95f, 1), "METAL GEAR RISING: REVENGEANCE");
    ImGui::Spacing();
    ImGui::TextUnformatted("PREPARING GRAPHICS");
    ImGui::Spacing();
    if (progress.total) {
      ImGui::Text("Pipelines: %u / %u", progress.visited, progress.total);
      ImGui::ProgressBar(float(progress.visited) / float(progress.total), ImVec2(width, 22));
    } else {
      ImGui::TextUnformatted(progress.finished ? "No pipelines to prepare." : "Loading graphics cache...");
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("The first launch may take longer. Please wait.");
    ImGui::Text("Elapsed: %.0f s", now - started_);
    if (progress.finished) {
      if (progress.failed || progress.missing) {
        ImGui::TextUnformatted("Some entries could not be prepared. Continuing to game...");
      } else {
        ImGui::TextUnformatted("Ready. Starting game...");
      }
    }
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
  }
 private:
  double started_ = -1;
};
}  // namespace
#endif

#if defined(MGR_RENUT_RENDERER) && !defined(MGR_NATIVE_RENDERER) && REX_PLATFORM_SWITCH
// mgr-nx-deko (2026-10-22): the startup preparation of the deko3d build. Before the guest starts, every game shader is
// loaded and those the DKSH cache next to the NRO lacks are compiled (renut::gpu::PrewarmShaders), behind this screen,
// so no draw compiles a shader while playing.
#include <atomic>
#include <imgui.h>
#include <rex/ui/imgui_dialog.h>

REXCVAR_DEFINE_BOOL(mgr_startup_prewarm, true, "MGR cache",
                    "Show the shader preparation screen and load or compile every game shader before the game starts")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(MGR_SD_SHADERS)
#include "sd_shaders.h"  // switch2/shaderkit: the shaders built from the player's data000.cpk at the first start
#endif

namespace {
struct ShaderPrewarmState {
  std::atomic<uint32_t> done{0}, total{0}, compiled{0}, failed{0};
  std::atomic<bool> finished{false};
  // MGR_SD_SHADERS: the first start's build (shaderkit::Stage, -1 none); build_error is written before build_failed.
  std::atomic<int> build_stage{-1};
  std::atomic<uint32_t> build_done{0}, build_total{0};
  std::atomic<bool> build_failed{false};
  std::string build_error;
};
ShaderPrewarmState g_shader_prewarm;

class MgrShaderPrewarmDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit MgrShaderPrewarmDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}
  void OnDraw(ImGuiIO& io) override {
    const uint32_t done = g_shader_prewarm.done.load(), total = g_shader_prewarm.total.load();
    const uint32_t compiled = g_shader_prewarm.compiled.load(), failed = g_shader_prewarm.failed.load();
    const bool finished = g_shader_prewarm.finished.load();
    const double now = ImGui::GetTime();
    if (started_ < 0) started_ = now;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.025f, 0.045f, 0.065f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##mgr-shader-prewarm", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs);
    const float width = io.DisplaySize.x * 0.76f;
    ImGui::SetCursorPos(ImVec2(io.DisplaySize.x * 0.12f, io.DisplaySize.y * 0.34f));
    ImGui::BeginGroup();
    ImGui::TextColored(ImVec4(0.2f, 0.85f, 0.95f, 1), "METAL GEAR RISING: REVENGEANCE");
    ImGui::Spacing();
    ImGui::TextUnformatted("PREPARING SHADERS");
    ImGui::Spacing();
    const int stage = g_shader_prewarm.build_stage.load();
    if (g_shader_prewarm.build_failed.load()) {
      // MGR_SD_SHADERS: the game cannot draw without them; it does not start.
      ImGui::TextColored(ImVec4(1, 0.4f, 0.35f, 1), "The shaders could not be built from the game files:");
      ImGui::TextWrapped("%s", g_shader_prewarm.build_error.c_str());
      ImGui::Spacing();
      ImGui::TextUnformatted("Check game_root/media/data000.cpk next to the NRO, then press HOME to close.");
    } else if (stage >= 0 && stage <= 2) {
      // MGR_SD_SHADERS: the first start (shaderkit::Stage).
      static const char* const kStage[] = {"Reading the game files", "Translating shaders", "Saving"};
      const uint32_t bdone = g_shader_prewarm.build_done.load(), btotal = g_shader_prewarm.build_total.load();
      ImGui::TextUnformatted("First launch: building the shaders from your game files (once).");
      ImGui::Text("%s: %u / %u", kStage[stage], bdone, btotal);
      ImGui::ProgressBar(btotal ? float(bdone) / float(btotal) : 0.f, ImVec2(width, 22));
    } else if (total) {
      ImGui::Text("Shaders: %u / %u   (compiled now: %u)", done, total, compiled);
      ImGui::ProgressBar(float(done) / float(total), ImVec2(width, 22));
    } else {
      ImGui::TextUnformatted("Loading shader cache...");
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("The first launch may take longer. Please wait.");
    ImGui::Text("Elapsed: %.0f s", now - started_);
    if (finished)
      ImGui::TextUnformatted(failed ? "Some shaders could not be prepared. Starting game..." : "Ready. Starting game...");
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
  }

 private:
  double started_ = -1;
};
}  // namespace
#endif

class MgrApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<MgrApp>(new MgrApp(ctx, "mgr", PPCImageConfig));
  }

  std::string_view BuiltInConfig() const override {
#if defined(MGR_RENUT_RENDERER)
    return "sa2_renderer = \"renut\"\n"
#if defined(MGR_NATIVE_RENDERER)
           "sa2_renderer_native = false\n"
#endif
#if REX_PLATFORM_SWITCH && !REX_PLATFORM_SWITCH2  // Switch 2: plume's Vulkan back end on OunceVK
           "renut_gpu_backend = \"deko3d\"\n"
#else
           "renut_gpu_backend = \"vulkan\"\n"
#endif
           "input_xbox_layout = true\nmgr_shared_input = true\n"
           "sa2_renut_msaa = 0\nswitch_profile_report = false\nswitch_profile_stacks = false\n"
#if REX_PLATFORM_SWITCH2
           // Switch 2: a 720p render on the 1080p output (switch2_output_height), upscaled by FSR 1 (renut_fsr). A
           // 1080p render costs the GPU about 31 ms a frame in fights (no 60 fps); mgr.toml may still ask for it.
           "sa2_render_height_handheld = 720\nsa2_render_height_docked = 720\n"
           // The settings kept after the console tests of 2026-12-15 and 16 (mgr-propre.toml): built in, so an old
           // mgr.toml that lacks them no longer costs a third of the frame rate (mgr_124: 40 fps).
           "renut_fsr = true\nrenut_fsr_fp16 = true\nrenut_fsr_light = true\n"
           "banjo_prewarm_threads = 3\nbanjo_background_compile_core = -1\nrenut_frames_ahead = 1\n"
           "renut_merged_constant_binds = true\nrenut_vertex_base_push = true\nrenut_float_dedupe = true\n"
           "renut_vk_barrier_lean = true\nrenut_vs_output_trim = true\n"
           "mgr_havok_skip_piece_pairs = true\nmgr_cut_fast_ears = 1\nmgr_cut_fast_links = 1\n"
           "renut_shadow_skip_debris = true\nmgr_shadow_skip_debris_entries = 1\n"
           "renut_skip_debris_prepass = true\nmgr_skip_debris_prepass_entries = 1\n"
           "mgr_native_memcpy = true\nmgr_native_trig = 1\n"
           "kernel_critsec_barging = true\nkernel_critsec_spin = 1000\n";
#else
           "sa2_render_height_handheld = 360\nsa2_render_height_docked = 360\n";
#endif
#elif REX_PLATFORM_SWITCH
    // Performance baseline; explicit mgr.toml values still override these.
    return "sa2_renderer_native = true\ninput_xbox_layout = true\n"
           "sa2_render_height_handheld = 360\nsa2_render_height_docked = 360\n";
#else
    return {};
#endif
  }

  // The runtime defaults to no GPU plugin: select ReXGlue's Xenos implementation (emulated GPU, the reference of
  // porting-guide.md section 4), keeping an explicit command-line or config-file choice.
  void OnPostInitLogging() override {
#if defined(MGR_NATIVE_RENDERER) || defined(MGR_RENUT_RENDERER)
    sa2::enh::Resolve();
#endif
#if defined(MGR_RENUT_RENDERER)
    REXLOG_INFO("[mgr-deko] MGR reNut D3D renderer; upstream SA2 adf3a4eee524; built {} {}",
                __DATE__, __TIME__);
#endif
#if !REX_PLATFORM_SWITCH
    if (!rex::cvar::HasNonDefaultValue("gpu_plugin")) {
      rex::cvar::SetFlagByName("gpu_plugin", "xenos");
    }
#endif
#if defined(__SWITCH2__)
    {
      // Which build and which mgr.toml ran (its first line names the test).
      std::string first = "(not found)";
      if (__system_argc >= 1 && __system_argv && __system_argv[0]) {
        std::string path = __system_argv[0];
        path = path.substr(0, path.find_last_of('/') + 1) + "mgr.toml";
        if (FILE* f = std::fopen(path.c_str(), "r")) {
          char line[160] = {};
          if (std::fgets(line, sizeof(line), f)) first.assign(line, std::strcspn(line, "\r\n"));
          std::fclose(f);
        }
      }
      REXLOG_INFO("[switch2] build t1.08-sd (title update 0.0.4.4); mgr.toml: {}", first);
      // What the kept settings ended up as, the built-in values and mgr.toml's together.
      std::string kept;
      for (const char* key : {"mgr_cut_trial", "mgr_deep_profile", "mgr_indirect_mode", "mgr_world_ab", "mgr_player_probe", "mgr_cpu_probe", "renut_fsr_light", "banjo_prewarm_threads", "banjo_background_compile_core",
                              "renut_frames_ahead", "renut_merged_constant_binds", "renut_vertex_base_push",
                              "renut_float_dedupe", "renut_vk_barrier_lean", "renut_vs_output_trim",
                              "mgr_havok_skip_piece_pairs", "mgr_cut_split", "mgr_filter_once", "mgr_add_once", "mgr_hit_filter", "mgr_cut_spread", "mgr_cut_fast_ears", "mgr_cut_fast_links",
                              "renut_shadow_skip_debris", "mgr_shadow_skip_debris_entries", "renut_skip_debris_prepass",
                              "mgr_skip_debris_prepass_entries", "mgr_native_memcpy", "mgr_native_trig",
                              "kernel_critsec_barging", "kernel_critsec_spin"})
        kept += std::string(" ") + key + "=" + rex::cvar::GetFlagByName(key);
      REXLOG_INFO("[switch2] settings:{}", kept);
    }
#endif
#if defined(MGR_NATIVE_RENDERER)
    // Which of the renderer's switchable enhancements run (own key + group master), before any guest thread exists.
    REXLOG_INFO("[mgr-full] full-codegen-20261016 built {} {} scratch={} wwise_dsp={}",
                __DATE__, __TIME__, REXCVAR_GET(mgr_native_reuse_scratch),
                REXCVAR_GET(mgr_wwise_native_dsp));
    REXLOG_INFO("[mgr-fix] branch-renderer-20261016: verified dispatcher repair, restart16 and constant history");
    REXLOG_INFO("[mgr-direct] hotpaths-mgr-20261017: wide indices, fused vertex repack, bounded EDRAM scratch; direct-mgr-20261016 retained");
    REXLOG_INFO("[mgr-shadow] shadows-mgr-20261017: guarded MGR shadow geometry toggle; default off");
    REXLOG_INFO("[mgr-full] render heights handheld={} docked={} (explicit mgr.toml values override defaults)",
                rex::cvar::Query<int32_t>("sa2_render_height_handheld"),
                rex::cvar::Query<int32_t>("sa2_render_height_docked"));
#endif
  }

#if defined(MGR_NATIVE_RENDERER)
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
#if defined(MGR_RENUT_RENDERER)
    if (banjo::renut_gpu::Active()) return;
#endif
    if (me::native::Enabled() && REXCVAR_GET(mgr_startup_prewarm) &&
        rex::cvar::Query<bool>("sa2_native_pipelines_prewarm")) {
      prewarm_dialog_ = std::make_unique<MgrPrewarmDialog>(drawer);
    }
  }

  void LaunchModule() override {
    if (prewarm_dialog_) {
      REXLOG_INFO("[mgr-prewarm] Preparing graphics before guest launch");
      me::native::startup::Request();
      window()->RequestPresenterUIPaintFromUIThread();
      // Completion must not depend on drawing: a minimized window does not
      // paint, but still needs to launch the game after preparation finishes.
      prewarm_monitor_ = std::thread([this] {
        while (!prewarm_stop_.load(std::memory_order_acquire)) {
          const auto progress = me::native::startup::Read();
          if (!progress.finished) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
          }
          const int ticks = (progress.failed || progress.missing) ? 60 : 10;
          for (int i = 0; i < ticks; ++i) {
            if (prewarm_stop_.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
          }
          app_context().CallInUIThreadDeferred([this, progress] {
            if (closing_) return;
            REXLOG_INFO("[mgr-prewarm] Startup ready: {}/{} visited, {} prepared, {} missing, {} other settings, {} failed; launching game",
                        progress.visited, progress.total, progress.prepared, progress.missing,
                        progress.other, progress.failed);
            prewarm_dialog_.reset();
            ReXApp::LaunchModule();
          });
          return;
        }
      });
      return;
    }
    ReXApp::LaunchModule();
  }

  bool OnWindowCloseRequested() override {
    closing_ = true;
    prewarm_stop_.store(true, std::memory_order_release);
    return true;
  }
#endif

  // Stage 4: with sa2_renderer_native = true the graphics system is the app's native Vulkan renderer (src/me), and the
  // emulated Xenos GPU plugin is not loaded (ReXApp only loads it when config.graphics is empty).
  void OnPreSetup(rex::RuntimeConfig& config) override {
    // MGR is single-player and only guest user 0 has a signed-in profile.
    // With slot assignment an attached Joy-Con reserves user 0, and Start on
    // a Bluetooth pad selects a user that cannot finish the sign-in flow.
    config.input_factory = [](bool tool_mode) -> std::unique_ptr<rex::system::IInputSystem> {
      auto input = rex::input::CreateDefaultInputSystem(tool_mode);
      if (REXCVAR_GET(mgr_shared_input)) {
        input->SetDeviceAssignment(std::make_unique<rex::input::SharedAssignment>());
        REXLOG_INFO("[mgr-input] Shared player 1: all controllers use the signed-in profile");
      }
      return input;
    };
#if defined(MGR_RENUT_RENDERER)
    if (banjo::renut_gpu::Active()) {
      renut::gpu::ConfigureRuntime(config);
      REXLOG_INFO("graphics: MGR Direct3D through reNut/plume (no PM4 ring or EDRAM model)");
      return;
    }
#endif
#if defined(MGR_NATIVE_RENDERER)
    if (me::native::Enabled()) {
      config.graphics = me::native::CreateGraphicsSystem();
      REXLOG_INFO("graphics: native Vulkan renderer (PM4 ring)");
    }
#endif
  }

#if defined(MGR_RENUT_RENDERER)
#if defined(MGR_RENUT_RENDERER) && !defined(MGR_NATIVE_RENDERER) && REX_PLATFORM_SWITCH
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
#if defined(MGR_SD_SHADERS)
    // A first start's build needs the screen and its thread, whatever mgr_startup_prewarm says, and whether the
    // shaders are on the SD card is only known later (sd_shaders::Init, OnFinalizePaths): always.
    const bool build = true;
#else
    const bool build = false;
#endif
    if (banjo::renut_gpu::Active() && (build || REXCVAR_GET(mgr_startup_prewarm)))
      prewarm_dialog_ = std::make_unique<MgrShaderPrewarmDialog>(drawer);
  }

  // The guest starts once every shader is prepared; the preparation runs on its own thread (the UI thread keeps
  // drawing the screen), and its end does not depend on drawing.
  void LaunchModule() override {
    if (!prewarm_dialog_) {
      ReXApp::LaunchModule();
      return;
    }
    REXLOG_INFO("[mgr-prewarm] Preparing shaders before guest launch");
    window()->RequestPresenterUIPaintFromUIThread();
    prewarm_worker_ = std::thread([this] {
#if defined(MGR_SD_SHADERS)
      if (!mgr::sd_shaders::Ready()) {
        std::string error;
        const bool built = mgr::sd_shaders::Build(
            [](int stage, size_t done, size_t total) {
              g_shader_prewarm.build_total.store(uint32_t(total));
              g_shader_prewarm.build_done.store(uint32_t(done));
              g_shader_prewarm.build_stage.store(stage);
            },
            error);
        if (!built) {
          g_shader_prewarm.build_error = error;
          g_shader_prewarm.build_failed.store(true);
          return;  // no game without its shaders: the screen says why
        }
        g_shader_prewarm.build_stage.store(-1);
      }
#endif
      renut::gpu::PrewarmShaders([](uint32_t done, uint32_t total, uint32_t compiled, uint32_t failed) {
        g_shader_prewarm.total.store(total);
        g_shader_prewarm.compiled.store(compiled);
        g_shader_prewarm.failed.store(failed);
        g_shader_prewarm.done.store(done);
      });
      g_shader_prewarm.finished.store(true);
      for (int i = 0; i < 10; ++i) {
        if (prewarm_stop_.load(std::memory_order_acquire)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      app_context().CallInUIThreadDeferred([this] {
        if (closing_) return;
        REXLOG_INFO("[mgr-prewarm] Shaders ready: {} of {}, {} compiled now, {} failed; launching game",
                    g_shader_prewarm.done.load(), g_shader_prewarm.total.load(), g_shader_prewarm.compiled.load(),
                    g_shader_prewarm.failed.load());
        prewarm_dialog_.reset();
        ReXApp::LaunchModule();
      });
    });
  }

  bool OnWindowCloseRequested() override {
    closing_ = true;
    prewarm_stop_.store(true, std::memory_order_release);
    return true;
  }
#endif

  void OnPostLaunchModule(rex::system::XThread* thread) override {
    if (thread && banjo::renut_gpu::Active()) {
      // MGR indexes its five-way job scheduler by the guest PCR's logical CPU.
      // The SDK's default round-robin choice also counts host service threads;
      // removing the emulated GPU changes that choice and can select an
      // unregistered slot (-1). Set the primary guest CPU before it starts.
      // This changes guest-visible identity, independently of host core pinning.
      thread->SetAffinity(1u);
      REXLOG_INFO("[mgr-deko] Main guest thread starts on logical CPU 0");
    }
  }

  std::unique_ptr<rex::ui::ImmediateDrawer> OnCreateImmediateDrawer() override {
    if (banjo::renut_gpu::Active()) return renut::gpu::CreateOverlayDrawer();
    return ReXApp::OnCreateImmediateDrawer();
  }

  void OnWindowPixelSizeChanged(uint32_t width, uint32_t height) override {
    ReXApp::OnWindowPixelSizeChanged(width, height);
    if (banjo::renut_gpu::Active()) renut::gpu::OnWindowResized();
  }

  std::optional<rex::PathConfig> OnFinalizePaths(const rex::PathConfig& defaults,
      std::function<void(rex::PathConfig)> resume) override {
#if defined(MGR_SD_SHADERS) && REX_PLATFORM_SWITCH
    // Before the renderer: its pipeline prebuild reads the shader table as it starts.
    if (banjo::renut_gpu::Active()) mgr::sd_shaders::Init(defaults.game_data_root.string());
#endif
    if (banjo::renut_gpu::Active() &&
        !renut::gpu::StartRenderer(app_context(), [this] { return imgui_drawer(); })) {
      throw std::runtime_error("MGR: failed to start the reNut graphics backend");
    }
    return ReXApp::OnFinalizePaths(defaults, std::move(resume));
  }
#endif

  // Go/no-go measurements (MGR-PORT-PLAN.md, stage 3): --perf_log_csv=<file> writes one CSV row per presented frame
  // (draw_calls, fps, frame_time_us, vertices_processed, ...), counted by the emulated GPU. The SDK defines the cvar
  // and the writer (core/perf/counter.cpp) but nothing opens the file, so the app does. Only in builds with
  // REXGLUE_ENABLE_PERF_COUNTERS (every configuration but Release).
  void OnPostSetup() override {
    if (auto* rt = runtime()) {
      mgr::RegisterMissingFunctions(rt->function_dispatcher());
    }
    // Switch 2 (2026-12-15): the PGO-instrumented build (MGR_PGO=generate) saves its counts to pgo/ next to the NRO
    // every 2 minutes, at the HOME menu and at exit (src/sa2_pgo.cpp); nothing in other builds.
    sa2::pgo::Start();
#if defined(MGR_NATIVE_RENDERER) || defined(MGR_RENUT_RENDERER)
    sa2::enh::StartReport();
    sa2::render::RegisterKeys();
#endif
#if defined(MGR_RENUT_RENDERER)
    if (banjo::renut_gpu::Active()) {
      sa2::capture::StartWithSource([](rex::ui::RawImage& image) {
        return renut::gpu::CaptureFrame(image);
      });
    }
#endif
#if defined(MGR_NATIVE_RENDERER)
    #if !REX_PLATFORM_SWITCH
    rex::ui::RegisterBind("bind_mgr_fps_test", "F10", "Toggle the MGR 30 FPS speed test", [] {
      const int next = rex::cvar::Query<int32_t>("mgr_fps_limit") == 30 ? 0 : 30;
      rex::cvar::SetFlagByName("mgr_fps_limit", std::to_string(next));
      REXLOG_INFO("[mgr-bench] FPS cap changed to {} (0 = game default; guest clock unchanged)", next);
    });
    #endif
#if defined(MGR_RENUT_RENDERER)
    if (!banjo::renut_gpu::Active())
#endif
    sa2::capture::Start([this]() -> rex::ui::Presenter* {
      const auto* rt = runtime();
      const auto* graphics = rt ? rt->graphics_system() : nullptr;
      return graphics ? graphics->presenter() : nullptr;
    });
#endif
    const auto path = rex::cvar::Query<std::string>("perf_log_csv");
    if (path.empty()) {
      return;
    }
#if defined(REXGLUE_ENABLE_PERF_COUNTERS)
    rex::perf::SetCsvLogPath(path);
    REXLOG_INFO("perf: per-frame counters written to {}", path);
#else
    REXLOG_WARN("perf: perf_log_csv ignored, this build has no perf counters (Release)");
#endif
  }

  // Switch 2: the PGO-instrumented build saves its counts at the HOME menu (the game may be closed from there).
  void OnWindowFocusChanged(bool focused) override {
    if (!focused) sa2::pgo::DumpNow();
  }

  void OnShutdown() override {
    sa2::pgo::Stop();  // Switch 2: MGR_PGO=generate
#if defined(MGR_RENUT_RENDERER)
    sa2::capture::Stop();
    if (banjo::renut_gpu::Active()) renut::gpu::ShutdownRenderer();
#endif
#if defined(MGR_RENUT_RENDERER) && !defined(MGR_NATIVE_RENDERER) && REX_PLATFORM_SWITCH
    closing_ = true;
    prewarm_stop_.store(true, std::memory_order_release);
    if (prewarm_worker_.joinable()) prewarm_worker_.join();
    prewarm_dialog_.reset();
#endif
#if defined(MGR_NATIVE_RENDERER)
    closing_ = true;
    prewarm_stop_.store(true, std::memory_order_release);
    if (prewarm_monitor_.joinable()) prewarm_monitor_.join();
    prewarm_dialog_.reset();
    sa2::capture::Stop();
#endif
  }

  // Without --game_data_root, look for game_root/ or assets/game_root/ next to the executable or in a parent folder.
  void OnConfigurePaths(rex::PathConfig& paths) override {
    FindGameFolder(paths);
    UseTitleUpdate(paths);
  }

  // This build is the code of the title update (0.0.4.4): it needs update/ next to game_root (default.xexp and
  // patch_data/, the content of the update's package). Its saves live in their own folder, started from a copy of the
  // base game's, so that the base build's are never written.
  static void UseTitleUpdate(rex::PathConfig& paths) {
    std::error_code ec;
    if (paths.update_data_root.empty())
      paths.update_data_root = paths.game_data_root.parent_path() / "update";
    if (!std::filesystem::is_regular_file(paths.update_data_root / "default.xexp", ec)) {
      // The base game's data with this code would run wild: the missing file becomes the "does not exist" message.
      paths.game_data_root = paths.update_data_root / "default.xexp";
      return;
    }
    const auto base = paths.user_data_root;
    if (base.empty() || base.filename() == "mgr-dlc")
      return;
    paths.user_data_root = base.parent_path() / "mgr-dlc";
    // mgr-dlc can already be there with the DLC in it: the saves are the folders of the profiles (not 0000000000000000).
    // File by file with stdio: std::filesystem::copy leaves an empty file and stops here (t1.02, an empty GameData_00).
    // A save already there is kept, unless it is such an empty one.
    for (const auto& entry : std::filesystem::directory_iterator(base, ec)) {
      const auto name = entry.path().filename();
      std::error_code err;
      if (!entry.is_directory(err) || name == "cache" || name == "0000000000000000") continue;
      for (std::filesystem::recursive_directory_iterator it(entry.path(), err), end; !err && it != end; it.increment(err)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const auto to = paths.user_data_root / name / it->path().lexically_relative(entry.path());
        const auto size = std::filesystem::file_size(it->path(), e2);
        if (e2 || !size) continue;
        const auto there = std::filesystem::file_size(to, e2);
        if (!e2 && there) continue;
        std::filesystem::create_directories(to.parent_path(), e2);
        CopySaveFile(it->path().string(), to.string(), size);
      }
    }
  }

  // Through a temporary name: a copy cut short is never taken for a save.
  static bool CopySaveFile(const std::string& from, const std::string& to, uint64_t size) {
    const std::string part = to + ".part";
    uint64_t done = 0;
    bool ok = false;
    if (FILE* in = std::fopen(from.c_str(), "rb")) {
      if (FILE* out = std::fopen(part.c_str(), "wb")) {
        std::vector<char> buffer(64 * 1024);
        ok = true;
        while (const size_t n = std::fread(buffer.data(), 1, buffer.size(), in)) {
          if (std::fwrite(buffer.data(), 1, n, out) != n) { ok = false; break; }
          done += n;
        }
        if (std::fclose(out) != 0) ok = false;
      }
      std::fclose(in);
    }
    ok = ok && done == size;
    if (ok) {
      std::remove(to.c_str());
      ok = std::rename(part.c_str(), to.c_str()) == 0;
    }
    if (!ok) std::remove(part.c_str());
    return ok;
  }

  static void FindGameFolder(rex::PathConfig& paths) {
    if (!paths.game_data_root.empty()) {
      return;
    }
    std::error_code ec;
    const auto folder = rex::filesystem::GetExecutableFolder();
    if (folder.empty()) {
      return;
    }
    for (auto candidate = folder; !candidate.empty(); candidate = candidate.parent_path()) {
      for (const auto& sub : {std::filesystem::path("game_root"),
                              std::filesystem::path("assets") / "game_root"}) {
        if (std::filesystem::is_regular_file(candidate / sub / "default.xex", ec)) {
          paths.game_data_root = candidate / sub;
          return;
        }
      }
      if (candidate == candidate.parent_path()) {
        break;
      }
    }
  }

#if defined(MGR_RENUT_RENDERER) && !defined(MGR_NATIVE_RENDERER) && REX_PLATFORM_SWITCH
 private:
  std::unique_ptr<MgrShaderPrewarmDialog> prewarm_dialog_;
  std::thread prewarm_worker_;
  std::atomic<bool> prewarm_stop_{false};
  bool closing_ = false;
#endif
#if defined(MGR_NATIVE_RENDERER)
 private:
  std::unique_ptr<MgrPrewarmDialog> prewarm_dialog_;
  std::thread prewarm_monitor_;
  std::atomic<bool> prewarm_stop_{false};
  bool closing_ = false;
#endif
};

REX_DEFINE_APP(mgr, MgrApp::Create)
