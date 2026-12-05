#pragma once

#include "core/config.hpp"
#include "core/system_monitor.hpp"
#include "platform/interfaces.hpp"
#include "ui/viewer_window.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace vmoni::ui {

struct AppLaunchOptions {
    bool autostart = false;
    std::filesystem::path config_path;
    std::string executable_path;
};

class AppUI {
  public:
    explicit AppUI(PlatformBackend &backend, AppLaunchOptions options = {});
    ~AppUI();

    AppUI(const AppUI &) = delete;
    AppUI &operator=(const AppUI &) = delete;
    AppUI(AppUI &&) = delete;
    AppUI &operator=(AppUI &&) = delete;

    [[nodiscard]] bool init();
    void shutdown();

    [[nodiscard]] bool is_running() const noexcept { return running_; }
    void request_quit() noexcept { running_ = false; }

    /// Process a single SDL3 event (routes to dashboard or open ViewerWindows).
    void handle_event(const SDL_Event &event);

    /// Poll active captures, process statuses, and update viewer frames.
    void update();

    /// Render the main dashboard window and all open ViewerWindows.
    void render();

    /// Returns true if at least one interactive viewer window is currently open.
    [[nodiscard]] bool has_active_viewers() const noexcept { return !viewers_.empty(); }

    /// Closes all viewer windows, stops captures, and destroys all virtual displays.
    void emergency_reset_all_displays();

  private:
    struct ResolutionDraft {
        int width = 1920;
        int height = 1080;
        int refresh_hz = 60;
        float scale = 1.0f;
    };

    struct FallbackButton {
        SDL_FRect rect{};
        std::string label;
        SDL_Color bg{45, 58, 82, 255};
        SDL_Color border{90, 125, 175, 255};
        std::string action_id;
    };

    void run_preflight();
    void refresh_displays();
    void refresh_processes();

    void create_virtual_display();
    void destroy_virtual_display(const DisplayId &id);
    void apply_display_resolution(const DisplayId &id, const ResolutionDraft &draft);
    void toggle_temporary_primary(const DisplayId &id, bool enable);
    void toggle_viewer(const DisplayInfo &info);
    void close_viewer(const DisplayId &id);
    void launch_application();
    void terminate_process(uint64_t pid);

    void set_status(std::string message, bool is_error = false);
    [[nodiscard]] static std::vector<std::string> split_args(const std::string &raw);

    void load_and_apply_configuration();
    void save_configuration(bool sync_startup, bool silent = false);
    [[nodiscard]] AppConfig build_current_config(bool include_current_displays) const;
    void apply_ui_settings(const UiSettings &ui);
    [[nodiscard]] int find_gpu_index_by_id(const std::string &gpu_id) const;

    // Dear ImGui dashboard rendering (active when VMONI_USE_IMGUI_SDL3 == 1)
    void render_imgui_dashboard();
    void render_imgui_preflight_section();
    void render_imgui_system_monitor_section();
    void render_imgui_display_creator_section();
    void render_imgui_display_list_section();
    void render_imgui_startup_config_section();
    void render_imgui_app_launcher_section();

    // SDL3 native fallback dashboard (active when Dear ImGui SDL3 backend headers are absent)
    void render_fallback_dashboard();
    void handle_fallback_click(float x, float y);
    void handle_fallback_key(const SDL_KeyboardEvent &key);
    void execute_fallback_action(const std::string &action_id);

    PlatformBackend &backend_;
    AppLaunchOptions options_;
    std::filesystem::path config_path_;

    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    SDL_WindowID window_id_ = 0;
    bool running_ = false;
    bool imgui_initialized_ = false;

    std::vector<PreflightCheck> preflight_checks_;
    std::vector<GpuDeviceInfo> gpus_;
    std::vector<DisplayInfo> displays_;
    std::vector<LaunchedProcess> launched_processes_;
    std::unordered_map<DisplayId, std::unique_ptr<ViewerWindow>> viewers_;
    std::unordered_map<DisplayId, ResolutionDraft> edit_drafts_;

    // Display creator state
    std::array<char, 64> new_name_buf_{};
    int new_width_ = 1920;
    int new_height_ = 1080;
    int new_refresh_preset_ = 0; // 0=60Hz, 1=120Hz, 2=144Hz, 3=Custom
    int new_custom_refresh_hz_ = 90;
    float new_scale_ = 1.0f;
    bool new_temp_primary_ = false;
    int new_display_mode_ = 0; // 0 = Isolated App Display, 1 = OS Extended Monitor (VKMS)
    int new_gpu_idx_ = 0;      // 0 = Auto, 1..N = gpus_[idx - 1]
    uint32_t display_counter_ = 1;

    // App launcher state
    std::array<char, 512> app_exec_buf_{};
    std::array<char, 512> app_args_buf_{};
    std::array<char, 512> app_workdir_buf_{};
    int selected_display_idx_ = 0;
    int launch_gpu_idx_ = 0; // 0 = Auto, 1..N = gpus_[idx - 1]
    bool launch_temp_primary_ = false;

    // Status bar
    std::string status_message_;
    bool status_is_error_ = false;

    // System monitor (background 1 Hz sampler + 60-sample sparkline history)
    SystemMonitor system_monitor_;
    SystemMetrics sys_metrics_;
    uint64_t last_sys_sample_ = 0;
    std::array<float, 60> cpu_history_{};
    std::array<float, 60> ram_history_{};
    std::array<float, 60> gpu_history_{};
    size_t history_offset_ = 0;

    // Startup & persistent configuration state
    StartupConfig startup_cfg_;
    std::vector<DisplayConfig> saved_display_profiles_;
    std::vector<AppLaunchPreset> saved_app_presets_;
    bool startup_supported_ = false;
    bool startup_registered_ = false;
    bool config_loaded_ = false;

    // Fallback UI clickable buttons rebuilt each frame
    std::vector<FallbackButton> fallback_buttons_;
};

} // namespace vmoni::ui
