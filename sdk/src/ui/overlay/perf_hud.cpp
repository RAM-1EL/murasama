/**
 * @file        ui/overlay/perf_hud.cpp
 *
 * @brief       Switch 2 port: the performance counter, toggled with L3 + R3 as in Trishula.
 *
 * Top-left, no title bar, no input: FPS (the last second and the ten-second average), the render resolution,
 * the CPU in use (600 % = the six cores) with the number of threads, and the four busiest threads. The figures
 * come from the profiler thread once per second (switch_perf.cpp, HudStep).
 *
 * @license     BSD 3-Clause License
 */
#include <rex/platform.h>

#if REX_PLATFORM_SWITCH2

#include <imgui.h>
#include <memory>

#include <rex/ui/imgui_dialog.h>
#include <rex/ui/switch_perf_hud.h>

namespace rex::ui {
namespace {

class PerfHudDialog final : public ImGuiDialog {
 public:
  explicit PerfHudDialog(ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    (void)io;
    RexSwitchPerfHudData d{};
    const bool valid = RexSwitchPerfHudRead(&d);
    ImGui::SetNextWindowPos(ImVec2(12, 12), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##perf_hud", nullptr, kFlags)) {
      if (!valid) {
        ImGui::TextUnformatted("...");
      } else {
        // Green at 59.5+, yellow at 29.5+, red below (MGR runs at 60).
        const ImVec4 color = d.fps >= 59.5f ? ImVec4(0.3f, 1.0f, 0.3f, 1.0f)
                             : d.fps >= 29.5f ? ImVec4(1.0f, 0.9f, 0.2f, 1.0f)
                                              : ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
        ImGui::TextColored(color, "%.1f FPS", d.fps);
        ImGui::SameLine();
        ImGui::TextDisabled("(moy. %.1f)", d.fps_average);
        ImGui::Text("%ux%u", d.width, d.height);
        ImGui::Text("CPU %.0f%% / 600%%  %u threads", d.cpu_total, d.threads);
        for (uint32_t k = 0; k < d.top_count; ++k) {
          ImGui::TextDisabled("%5.1f%%  %s", d.top_cpu[k], d.top_name[k]);
        }
      }
    }
    ImGui::End();
  }
};

}  // namespace

std::unique_ptr<ImGuiDialog> CreatePerfHud(ImGuiDrawer* drawer) {
  return std::make_unique<PerfHudDialog>(drawer);
}

}  // namespace rex::ui

#endif  // REX_PLATFORM_SWITCH2
