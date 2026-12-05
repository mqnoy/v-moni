#include "core/version.hpp"
#include "ui/app_ui.hpp"
#include "ui/skeuo_theme.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

#if defined(VMONI_HAS_IMGUI) && __has_include("imgui.h") && __has_include("imgui_impl_sdl3.h") &&                      \
                                                                          __has_include("imgui_impl_sdlrenderer3.h")
#define VMONI_USE_IMGUI_SDL3 1
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#else
#define VMONI_USE_IMGUI_SDL3 0
#endif

namespace vmoni::ui {

namespace {

const char *display_state_label(DisplayState state) {
    switch (state) {
    case DisplayState::Stopped:
        return "Stopped";
    case DisplayState::Starting:
        return "Starting";
    case DisplayState::Running:
        return "Running";
    case DisplayState::Error:
        return "Error";
    }
    return "Unknown";
}

constexpr int kRefreshPresets[] = {60, 120, 144};

} // namespace

AppUI::AppUI(PlatformBackend &backend, AppLaunchOptions options)
    : backend_(backend), options_(std::move(options)),
      config_path_(options_.config_path.empty() ? ConfigStore::default_config_path() : options_.config_path) {
    std::snprintf(new_name_buf_.data(), new_name_buf_.size(), "Virtual Display 1");
#if defined(_WIN32)
    std::snprintf(app_exec_buf_.data(), app_exec_buf_.size(), "notepad.exe");
#elif defined(__APPLE__)
    std::snprintf(app_exec_buf_.data(), app_exec_buf_.size(), "/System/Applications/TextEdit.app");
#else
    std::snprintf(app_exec_buf_.data(), app_exec_buf_.size(), "vkcube");
#endif
}

AppUI::~AppUI() { shutdown(); }

bool AppUI::init() {
    if (running_) {
        return true;
    }

    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    const std::string title = "v-moni v" + std::string(vmoni::version()) + " — Virtual Display Manager";
    window_ = SDL_CreateWindow(title.c_str(), 1120, 760, flags);
    if (!window_) {
        return false;
    }

    if (SDL_Surface *icon = SDL_LoadBMP("assets/v-moni.bmp")) {
        SDL_SetWindowIcon(window_, icon);
        SDL_DestroySurface(icon);
    } else if (SDL_Surface *icon_parent = SDL_LoadBMP("../assets/v-moni.bmp")) {
        SDL_SetWindowIcon(window_, icon_parent);
        SDL_DestroySurface(icon_parent);
    }

    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }

    // Disable blocking VSync on the Manager window so an occluded Manager window on Wayland
    // never throttles the main loop (and Viewer windows) down to 1 FPS.
    SDL_SetRenderVSync(renderer_, 0);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    window_id_ = SDL_GetWindowID(window_);

#if VMONI_USE_IMGUI_SDL3
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    skeuo::ApplySkeuoStyle();

    if (ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_) && ImGui_ImplSDLRenderer3_Init(renderer_)) {
        imgui_initialized_ = true;
    }
#endif

    running_ = true;
    system_monitor_.start(1000);
    run_preflight();
    refresh_displays();

    set_status("Ready", false);
    load_and_apply_configuration();
    return true;
}

void AppUI::shutdown() {
    if (running_) {
        save_configuration(false, true);
    }

    system_monitor_.stop();

    // Close all open interactive viewers and stop capture streams first.
    std::vector<DisplayId> open_ids;
    open_ids.reserve(viewers_.size());
    for (const auto &[id, _] : viewers_) {
        open_ids.push_back(id);
    }
    for (const auto &id : open_ids) {
        close_viewer(id);
    }

#if VMONI_USE_IMGUI_SDL3
    if (imgui_initialized_) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }
#endif

    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    window_id_ = 0;
    running_ = false;
}

void AppUI::set_status(std::string message, bool is_error) {
    status_message_ = std::move(message);
    status_is_error_ = is_error;
}

int AppUI::find_gpu_index_by_id(const std::string &gpu_id) const {
    if (gpu_id.empty()) {
        return 0;
    }
    for (size_t i = 0; i < gpus_.size(); ++i) {
        if (gpus_[i].id == gpu_id) {
            return static_cast<int>(i + 1);
        }
    }
    return 0;
}

void AppUI::apply_ui_settings(const UiSettings &ui) {
    if (!ui.display_name.empty()) {
        std::snprintf(new_name_buf_.data(), new_name_buf_.size(), "%s", ui.display_name.c_str());
    }
    new_width_ = std::clamp(ui.width, 320, 7680);
    new_height_ = std::clamp(ui.height, 240, 4320);
    new_refresh_preset_ = std::clamp(ui.refresh_preset, 0, 3);
    new_custom_refresh_hz_ = std::clamp(ui.custom_refresh_hz, 24, 500);
    new_scale_ = std::clamp(ui.scale, 0.5f, 4.0f);
    new_temp_primary_ = ui.temporary_primary;
    new_display_mode_ = std::clamp(ui.display_mode, 0, 1);
    new_gpu_idx_ = find_gpu_index_by_id(ui.preferred_gpu_id);

    if (!ui.launcher_executable.empty()) {
        std::snprintf(app_exec_buf_.data(), app_exec_buf_.size(), "%s", ui.launcher_executable.c_str());
    }
    std::snprintf(app_args_buf_.data(), app_args_buf_.size(), "%s", ui.launcher_args.c_str());
    std::snprintf(app_workdir_buf_.data(), app_workdir_buf_.size(), "%s", ui.launcher_working_dir.c_str());
    launch_temp_primary_ = ui.launcher_temp_primary;
    launch_gpu_idx_ = find_gpu_index_by_id(ui.launcher_gpu_id);
}

AppConfig AppUI::build_current_config(bool include_current_displays) const {
    AppConfig cfg;
    cfg.startup = startup_cfg_;

    cfg.ui_settings.display_name = std::string(new_name_buf_.data());
    cfg.ui_settings.width = new_width_;
    cfg.ui_settings.height = new_height_;
    cfg.ui_settings.refresh_preset = new_refresh_preset_;
    cfg.ui_settings.custom_refresh_hz = new_custom_refresh_hz_;
    cfg.ui_settings.scale = new_scale_;
    cfg.ui_settings.temporary_primary = new_temp_primary_;
    cfg.ui_settings.display_mode = new_display_mode_;
    if (new_gpu_idx_ > 0 && new_gpu_idx_ <= static_cast<int>(gpus_.size())) {
        cfg.ui_settings.preferred_gpu_id = gpus_[static_cast<size_t>(new_gpu_idx_ - 1)].id;
    }

    cfg.ui_settings.launcher_executable = std::string(app_exec_buf_.data());
    cfg.ui_settings.launcher_args = std::string(app_args_buf_.data());
    cfg.ui_settings.launcher_working_dir = std::string(app_workdir_buf_.data());
    cfg.ui_settings.launcher_temp_primary = launch_temp_primary_;
    if (launch_gpu_idx_ > 0 && launch_gpu_idx_ <= static_cast<int>(gpus_.size())) {
        cfg.ui_settings.launcher_gpu_id = gpus_[static_cast<size_t>(launch_gpu_idx_ - 1)].id;
    }
    if (!displays_.empty()) {
        const int idx = std::clamp(selected_display_idx_, 0, static_cast<int>(displays_.size()) - 1);
        cfg.ui_settings.launcher_target_display_id = displays_[static_cast<size_t>(idx)].config.id;
    }

    if (include_current_displays) {
        for (const auto &d : displays_) {
            cfg.display_profiles.push_back(d.config);
        }
    } else {
        cfg.display_profiles = saved_display_profiles_;
    }

    cfg.app_presets = saved_app_presets_;
    if (startup_cfg_.auto_launch_presets && !cfg.ui_settings.launcher_executable.empty()) {
        AppLaunchPreset preset;
        preset.name = "Startup App";
        preset.executable = cfg.ui_settings.launcher_executable;
        preset.args = split_args(cfg.ui_settings.launcher_args);
        preset.working_dir = cfg.ui_settings.launcher_working_dir;
        preset.preferred_display_id = cfg.ui_settings.launcher_target_display_id;
        preset.set_temporary_primary = cfg.ui_settings.launcher_temp_primary;
        preset.preferred_gpu_id = cfg.ui_settings.launcher_gpu_id;
        if (cfg.app_presets.empty()) {
            cfg.app_presets.push_back(std::move(preset));
        } else {
            cfg.app_presets[0] = std::move(preset);
        }
    }

    return cfg;
}

void AppUI::save_configuration(bool sync_startup, bool silent) {
    // On explicit save (sync_startup == true), always persist the exact current displays list.
    // On automatic shutdown save (sync_startup == false), update display profiles if displays are
    // currently active, otherwise preserve previously saved profiles.
    const bool use_current_displays = sync_startup || !displays_.empty();
    const AppConfig cfg = build_current_config(use_current_displays);
    saved_display_profiles_ = cfg.display_profiles;
    saved_app_presets_ = cfg.app_presets;

    const auto save_res = ConfigStore::save_to_file(config_path_, cfg);
    if (!save_res.is_ok()) {
        if (!silent) {
            set_status("Failed to save configuration: " + save_res.error(), true);
        }
        return;
    }

    if (sync_startup && backend_.startup && backend_.startup->is_supported()) {
        const auto startup_res =
            backend_.startup->set_enabled(startup_cfg_.run_at_startup, options_.executable_path, {"--autostart"});
        if (!startup_res.is_ok()) {
            if (!silent) {
                set_status("Saved config, but startup registration failed: " + startup_res.error(), true);
            }
            return;
        }
        startup_registered_ = backend_.startup->is_enabled();
    }

    if (!silent) {
        if (sync_startup && startup_cfg_.run_at_startup) {
            set_status("Configuration saved & Run at Startup enabled (" + config_path_.string() + ")", false);
        } else {
            set_status("Configuration saved to " + config_path_.string(), false);
        }
    }
}

void AppUI::load_and_apply_configuration() {
    startup_supported_ = backend_.startup && backend_.startup->is_supported();
    startup_registered_ = startup_supported_ && backend_.startup->is_enabled();

    std::error_code ec;
    if (!std::filesystem::exists(config_path_, ec) || ec) {
        startup_cfg_.run_at_startup = startup_registered_;
        return;
    }

    auto load_res = ConfigStore::load_from_file(config_path_);
    if (!load_res.is_ok()) {
        set_status("Failed to load saved config: " + load_res.error(), true);
        return;
    }

    const AppConfig &cfg = load_res.value();
    config_loaded_ = true;
    startup_cfg_ = cfg.startup;
    if (startup_supported_) {
        startup_cfg_.run_at_startup = startup_registered_ || cfg.startup.run_at_startup;
    }
    saved_display_profiles_ = cfg.display_profiles;
    saved_app_presets_ = cfg.app_presets;
    apply_ui_settings(cfg.ui_settings);

    const bool should_restore = options_.autostart || startup_cfg_.auto_restore_displays;
    if (!should_restore || saved_display_profiles_.empty() || !backend_.display) {
        set_status("Loaded saved configuration", false);
        return;
    }

    uint32_t restored_count = 0;
    for (const auto &profile : saved_display_profiles_) {
        auto create_res = backend_.display->create_display(profile);
        if (create_res.is_ok()) {
            ++restored_count;
            const auto &created = create_res.value();
            ResolutionDraft draft{};
            draft.width = static_cast<int>(created.config.resolution.width);
            draft.height = static_cast<int>(created.config.resolution.height);
            draft.refresh_hz = static_cast<int>(created.config.resolution.refresh_hz);
            draft.scale = created.config.resolution.scale;
            edit_drafts_[created.config.id] = draft;

            if (created.config.id.rfind("vdisp-", 0) == 0) {
                const uint32_t num = static_cast<uint32_t>(std::strtoul(created.config.id.substr(6).c_str(), nullptr, 10));
                if (num >= display_counter_) {
                    display_counter_ = num + 1;
                }
            }
        }
    }

    refresh_displays();

    if (!cfg.ui_settings.launcher_target_display_id.empty()) {
        for (size_t i = 0; i < displays_.size(); ++i) {
            if (displays_[i].config.id == cfg.ui_settings.launcher_target_display_id) {
                selected_display_idx_ = static_cast<int>(i);
                break;
            }
        }
    }

    if (startup_cfg_.auto_open_viewers) {
        const auto snapshot = displays_;
        for (const auto &d : snapshot) {
            toggle_viewer(d);
        }
    }

    if (startup_cfg_.auto_launch_presets && backend_.launcher && !displays_.empty()) {
        for (const auto &preset : saved_app_presets_) {
            if (preset.executable.empty()) {
                continue;
            }
            LaunchRequest req{};
            req.executable = preset.executable;
            req.args = preset.args;
            req.working_dir = preset.working_dir;
            req.target_display = preset.preferred_display_id;
            if (req.target_display.empty()) {
                req.target_display = displays_[0].config.id;
            }
            req.set_temporary_primary = preset.set_temporary_primary;
            req.preferred_gpu_id = preset.preferred_gpu_id;
            auto lres = backend_.launcher->launch(req);
            if (lres.is_ok()) {
                launched_processes_.push_back(lres.value());
            }
        }
    }

    if (restored_count > 0) {
        set_status(std::string(options_.autostart ? "Autostart: restored " : "Restored ") +
                       std::to_string(restored_count) + " virtual display(s) from saved configuration",
                   false);
    }
}

void AppUI::run_preflight() {
    if (!backend_.display) {
        preflight_checks_.clear();
        gpus_.clear();
        return;
    }
    preflight_checks_ = backend_.display->run_preflight();
    gpus_ = backend_.display->list_gpus();
    if (new_gpu_idx_ > static_cast<int>(gpus_.size())) {
        new_gpu_idx_ = 0;
    }
    if (launch_gpu_idx_ > static_cast<int>(gpus_.size())) {
        launch_gpu_idx_ = 0;
    }
}

void AppUI::refresh_displays() {
    if (!backend_.display) {
        displays_.clear();
        return;
    }
    displays_ = backend_.display->list_displays();

    // Sync viewer metadata and editable resolution drafts.
    for (const auto &d : displays_) {
        if (auto it = viewers_.find(d.config.id); it != viewers_.end() && it->second) {
            it->second->update_display_info(d);
        }
        if (edit_drafts_.find(d.config.id) == edit_drafts_.end()) {
            ResolutionDraft draft{};
            draft.width = static_cast<int>(d.config.resolution.width);
            draft.height = static_cast<int>(d.config.resolution.height);
            draft.refresh_hz = static_cast<int>(d.config.resolution.refresh_hz);
            draft.scale = d.config.resolution.scale;
            edit_drafts_[d.config.id] = draft;
        }
    }

    if (displays_.empty()) {
        selected_display_idx_ = 0;
    } else if (selected_display_idx_ >= static_cast<int>(displays_.size())) {
        selected_display_idx_ = static_cast<int>(displays_.size()) - 1;
    }
}

void AppUI::refresh_processes() {
    if (!backend_.launcher) {
        return;
    }
    for (auto &proc : launched_processes_) {
        if (proc.running && proc.pid != 0) {
            proc.running = backend_.launcher->is_running(proc.pid);
        }
    }
}

void AppUI::create_virtual_display() {
    if (!backend_.display) {
        set_status("No virtual display backend available.", true);
        return;
    }

    const int refresh_hz = (new_refresh_preset_ >= 0 && new_refresh_preset_ < 3)
                               ? kRefreshPresets[new_refresh_preset_]
                               : std::clamp(new_custom_refresh_hz_, 24, 500);

    DisplayConfig cfg{};
    cfg.id = "vdisp-" + std::to_string(display_counter_);
    cfg.name = std::string(new_name_buf_.data());
    if (cfg.name.empty()) {
        cfg.name = "Virtual Display " + std::to_string(display_counter_);
    }
    cfg.resolution.width = static_cast<uint32_t>(std::clamp(new_width_, 320, 7680));
    cfg.resolution.height = static_cast<uint32_t>(std::clamp(new_height_, 240, 4320));
    cfg.resolution.refresh_hz = static_cast<uint32_t>(refresh_hz);
    cfg.resolution.scale = std::clamp(new_scale_, 0.5f, 4.0f);
    cfg.temporary_primary = new_temp_primary_;
    cfg.mode = (new_display_mode_ == 1) ? DisplayMode::ExtendedOS : DisplayMode::IsolatedApp;
    if (new_gpu_idx_ > 0 && new_gpu_idx_ <= static_cast<int>(gpus_.size())) {
        cfg.preferred_gpu_id = gpus_[static_cast<size_t>(new_gpu_idx_ - 1)].id;
    }

    auto res = backend_.display->create_display(cfg);
    if (!res.is_ok()) {
        set_status("Failed to create display: " + res.error(), true);
        return;
    }

    display_counter_++;
    std::snprintf(new_name_buf_.data(), new_name_buf_.size(), "Virtual Display %u", display_counter_);

    const auto &created = res.value();
    ResolutionDraft draft{};
    draft.width = static_cast<int>(created.config.resolution.width);
    draft.height = static_cast<int>(created.config.resolution.height);
    draft.refresh_hz = static_cast<int>(created.config.resolution.refresh_hz);
    draft.scale = created.config.resolution.scale;
    edit_drafts_[created.config.id] = draft;

    refresh_displays();
    set_status("Created virtual display '" + created.config.name + "' (" + created.config.id + ")", false);
}

void AppUI::destroy_virtual_display(const DisplayId &id) {
    close_viewer(id);
    edit_drafts_.erase(id);

    if (!backend_.display) {
        return;
    }
    auto res = backend_.display->destroy_display(id);
    if (!res.is_ok()) {
        set_status("Failed to destroy display " + id + ": " + res.error(), true);
    } else {
        set_status("Destroyed virtual display " + id, false);
    }
    refresh_displays();
}

void AppUI::apply_display_resolution(const DisplayId &id, const ResolutionDraft &draft) {
    if (!backend_.display) {
        return;
    }
    Resolution r{};
    r.width = static_cast<uint32_t>(std::clamp(draft.width, 320, 7680));
    r.height = static_cast<uint32_t>(std::clamp(draft.height, 240, 4320));
    r.refresh_hz = static_cast<uint32_t>(std::clamp(draft.refresh_hz, 24, 500));
    r.scale = std::clamp(draft.scale, 0.5f, 4.0f);

    auto res = backend_.display->update_resolution(id, r);
    if (!res.is_ok()) {
        set_status("Failed to update resolution for " + id + ": " + res.error(), true);
    } else {
        set_status("Updated " + id + " to " + std::to_string(r.width) + "x" + std::to_string(r.height) + "@" +
                       std::to_string(r.refresh_hz) + "Hz",
                   false);
    }
    refresh_displays();
}

void AppUI::toggle_temporary_primary(const DisplayId &id, bool enable) {
    if (!backend_.display) {
        return;
    }
    auto res = backend_.display->set_temporary_primary(id, enable);
    if (!res.is_ok()) {
        set_status("Temporary primary update failed: " + res.error(), true);
    } else {
        set_status(enable ? ("Set " + id + " as temporary primary") : ("Cleared temporary primary on " + id), false);
    }
    refresh_displays();
}

void AppUI::toggle_viewer(const DisplayInfo &info) {
    const DisplayId &id = info.config.id;
    if (viewers_.find(id) != viewers_.end()) {
        close_viewer(id);
        set_status("Closed interactive viewer for " + id, false);
        return;
    }

    auto viewer = std::make_unique<ViewerWindow>(info, backend_.input.get());
    if (!viewer->init()) {
        set_status("Failed to open viewer window for " + id + ": " + SDL_GetError(), true);
        return;
    }

    if (backend_.capture) {
        auto cap_res = backend_.capture->start(id);
        if (!cap_res.is_ok()) {
            set_status("Viewer opened, but capture start failed: " + cap_res.error(), true);
        } else {
            set_status("Opened interactive viewer for " + id, false);
        }
    } else {
        set_status("Opened interactive viewer for " + id + " (no capture backend)", false);
    }

    viewers_[id] = std::move(viewer);
}

void AppUI::close_viewer(const DisplayId &id) {
    auto it = viewers_.find(id);
    if (it == viewers_.end()) {
        return;
    }
    if (backend_.capture) {
        (void)backend_.capture->stop(id);
    }
    if (it->second) {
        it->second->close();
    }
    viewers_.erase(it);
}

void AppUI::emergency_reset_all_displays() {
    std::vector<DisplayId> open_ids;
    open_ids.reserve(viewers_.size());
    for (const auto &[id, _] : viewers_) {
        open_ids.push_back(id);
    }
    for (const auto &id : open_ids) {
        close_viewer(id);
    }
    edit_drafts_.clear();

    if (!backend_.display) {
        return;
    }
    auto res = backend_.display->destroy_all_displays();
    if (!res.is_ok()) {
        set_status("Emergency reset error: " + res.error(), true);
    } else {
        set_status("Emergency Reset complete — all virtual displays destroyed.", false);
    }
    refresh_displays();
}

std::vector<std::string> AppUI::split_args(const std::string &raw) {
    std::vector<std::string> out;
    std::string current;
    bool in_quotes = false;
    char quote_char = '\0';

    for (char c : raw) {
        if (in_quotes) {
            if (c == quote_char) {
                in_quotes = false;
            } else {
                current.push_back(c);
            }
        } else if (c == '"' || c == '\'') {
            in_quotes = true;
            quote_char = c;
        } else if (c == ' ' || c == '\t') {
            if (!current.empty()) {
                out.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        out.push_back(std::move(current));
    }
    return out;
}

void AppUI::launch_application() {
    if (!backend_.launcher) {
        set_status("No app launcher backend available.", true);
        return;
    }
    if (displays_.empty()) {
        set_status("Create a virtual display before launching an application.", true);
        return;
    }

    const std::string exec_path(app_exec_buf_.data());
    if (exec_path.empty()) {
        set_status("Executable path cannot be empty.", true);
        return;
    }

    const int idx = std::clamp(selected_display_idx_, 0, static_cast<int>(displays_.size()) - 1);
    LaunchRequest req{};
    req.executable = exec_path;
    req.args = split_args(std::string(app_args_buf_.data()));
    req.working_dir = std::string(app_workdir_buf_.data());
    req.target_display = displays_[static_cast<size_t>(idx)].config.id;
    req.set_temporary_primary = launch_temp_primary_;
    if (launch_gpu_idx_ > 0 && launch_gpu_idx_ <= static_cast<int>(gpus_.size())) {
        req.preferred_gpu_id = gpus_[static_cast<size_t>(launch_gpu_idx_ - 1)].id;
    }

    auto res = backend_.launcher->launch(req);
    if (!res.is_ok()) {
        set_status("App launch failed: " + res.error(), true);
        return;
    }

    launched_processes_.push_back(res.value());
    set_status("Launched '" + req.executable + "' (PID " + std::to_string(res.value().pid) + ") on " +
                   req.target_display,
               false);
}

void AppUI::terminate_process(uint64_t pid) {
    if (!backend_.launcher) {
        return;
    }
    auto res = backend_.launcher->terminate(pid);
    if (!res.is_ok()) {
        set_status("Failed to terminate PID " + std::to_string(pid) + ": " + res.error(), true);
    } else {
        set_status("Terminated PID " + std::to_string(pid), false);
        for (auto &proc : launched_processes_) {
            if (proc.pid == pid) {
                proc.running = false;
            }
        }
    }
}

void AppUI::handle_event(const SDL_Event &event) {
    if (!running_) {
        return;
    }

    if (event.type == SDL_EVENT_QUIT) {
        running_ = false;
        return;
    }

    // Route event to any matching ViewerWindow first.
    for (auto &[id, viewer] : viewers_) {
        if (viewer && viewer->handle_event(event)) {
            return;
        }
    }

    // Handle dashboard window close.
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == window_id_) {
        running_ = false;
        return;
    }

#if VMONI_USE_IMGUI_SDL3
    if (imgui_initialized_) {
        ImGui_ImplSDL3_ProcessEvent(&event);
    }
#else
    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.windowID == window_id_ &&
        event.button.button == SDL_BUTTON_LEFT) {
        handle_fallback_click(event.button.x, event.button.y);
    } else if (event.type == SDL_EVENT_KEY_DOWN && event.key.windowID == window_id_) {
        handle_fallback_key(event.key);
    }
#endif
}

void AppUI::update() {
    if (!running_) {
        return;
    }

    // Remove viewers closed by the user via window close button.
    std::vector<DisplayId> closed_ids;
    for (const auto &[id, viewer] : viewers_) {
        if (!viewer || !viewer->is_open()) {
            closed_ids.push_back(id);
        }
    }
    for (const auto &id : closed_ids) {
        close_viewer(id);
    }

    // Acquire latest frames (Mailbox policy) for all open viewers.
    if (backend_.capture) {
        for (auto &[id, viewer] : viewers_) {
            if (!viewer || !viewer->is_open()) {
                continue;
            }
            if (auto frame = backend_.capture->acquire_latest_frame(id); frame.has_value()) {
                viewer->submit_frame(*frame);
            }
        }
    }

    refresh_processes();

    const SystemMetrics m = system_monitor_.latest();
    if (m.sample_count != last_sys_sample_) {
        last_sys_sample_ = m.sample_count;
        sys_metrics_ = m;
        cpu_history_[history_offset_] = m.cpu_percent;
        ram_history_[history_offset_] = m.ram_percent;
        float primary_gpu_util = 0.0f;
        for (const auto &g : m.gpus) {
            if (g.utilization_percent >= 0.0f) {
                primary_gpu_util = std::max(primary_gpu_util, g.utilization_percent);
            }
        }
        gpu_history_[history_offset_] = primary_gpu_util;
        history_offset_ = (history_offset_ + 1) % cpu_history_.size();
    }
}

void AppUI::render() {
    if (!running_ || !renderer_) {
        return;
    }

#if VMONI_USE_IMGUI_SDL3
    if (imgui_initialized_) {
        render_imgui_dashboard();
    } else {
        render_fallback_dashboard();
    }
#else
    render_fallback_dashboard();
#endif

    // Render all active interactive viewer windows.
    for (auto &[_, viewer] : viewers_) {
        if (viewer && viewer->is_open()) {
            viewer->render();
        }
    }
}

#if VMONI_USE_IMGUI_SDL3

void AppUI::render_imgui_dashboard() {
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    constexpr ImGuiWindowFlags kRootFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("v-moni Control Dashboard", nullptr, kRootFlags)) {
        const std::string backend_name = backend_.display ? backend_.display->backend_name() : "None";
        ImDrawList *dl = ImGui::GetWindowDrawList();

        // Studio Console Top Header Strip
        ImGui::BeginGroup();
        const ImVec2 hdr_pos = ImGui::GetCursorScreenPos();
        skeuo::DrawLedIndicator(dl, ImVec2(hdr_pos.x + 8.0f, hdr_pos.y + 11.0f), 5.0f,
                                 backend_.display ? skeuo::Palette::LedGreen : skeuo::Palette::LedRed,
                                 backend_.display != nullptr);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22.0f);
        ImGui::Text("v-moni Studio Console");
        ImGui::EndGroup();

        ImGui::SameLine(std::max(380.0f, ImGui::GetWindowWidth() - 255.0f));
        if (skeuo::TactileButton("Emergency Reset All", ImVec2(235.0f, 26.0f), IM_COL32(165, 42, 42, 255))) {
            emergency_reset_all_displays();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        render_imgui_preflight_section();
        ImGui::Spacing();
        render_imgui_system_monitor_section();
        ImGui::Spacing();

        if (ImGui::BeginTable("MainColumns", 2, ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("Left", ImGuiTableColumnFlags_WidthStretch, 0.56f);
            ImGui::TableSetupColumn("Right", ImGuiTableColumnFlags_WidthStretch, 0.44f);
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            render_imgui_display_creator_section();
            ImGui::Spacing();
            render_imgui_app_launcher_section();

            ImGui::TableSetColumnIndex(1);
            render_imgui_display_list_section();
            ImGui::Spacing();
            render_imgui_startup_config_section();

            ImGui::EndTable();
        }

        ImGui::Spacing();
        ImGui::Separator();
        if (!status_message_.empty()) {
            const ImVec2 st_pos = ImGui::GetCursorScreenPos();
            skeuo::DrawLedIndicator(dl, ImVec2(st_pos.x + 7.0f, st_pos.y + 9.0f), 4.0f,
                                     status_is_error_ ? skeuo::Palette::LedRed : skeuo::Palette::LedGreen, true);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 20.0f);
            const ImVec4 col = status_is_error_ ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f) : ImVec4(0.55f, 0.90f, 0.65f, 1.0f);
            ImGui::TextColored(col, "%s", status_message_.c_str());
            ImGui::SameLine();
        }
        ImGui::TextColored(ImVec4(0.62f, 0.65f, 0.71f, 1.0f),
                           "|  Backend: %s  |  Displays: %zu  |  Viewers: %zu",
                           backend_name.c_str(), displays_.size(), viewers_.size());
    }
    ImGui::End();

    ImGui::Render();
    SDL_SetRenderDrawColor(renderer_, 18, 20, 26, 255);
    SDL_RenderClear(renderer_);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    SDL_RenderPresent(renderer_);
}

void AppUI::render_imgui_preflight_section() {
    int failed_required = 0;
    int failed_optional = 0;
    for (const auto &chk : preflight_checks_) {
        if (!chk.passed) {
            if (chk.required) {
                failed_required++;
            } else {
                failed_optional++;
            }
        }
    }

    const ImVec4 banner_col = failed_required > 0 ? ImVec4(0.95f, 0.35f, 0.35f, 1.0f)
                                                  : (failed_optional > 0 ? ImVec4(0.95f, 0.78f, 0.30f, 1.0f)
                                                                         : ImVec4(0.35f, 0.85f, 0.50f, 1.0f));

    if (ImGui::CollapsingHeader("Pre-Flight Checks", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::TextColored(banner_col, "%s (%zu checks: %d required failed, %d warnings)",
                           failed_required > 0
                               ? "ACTION REQUIRED"
                               : (failed_optional > 0 ? "READY WITH WARNINGS" : "ALL PRE-FLIGHT CHECKS PASSED"),
                           preflight_checks_.size(), failed_required, failed_optional);
        ImGui::SameLine();
        if (ImGui::SmallButton("Re-run Pre-flight")) {
            run_preflight();
        }
#ifdef _WIN32
        if (failed_required > 0) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Install VDD Driver (Admin)")) {
                wchar_t exe_path[MAX_PATH]{};
                std::wstring exe_dir;
                if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) > 0) {
                    exe_dir = exe_path;
                    const size_t slash = exe_dir.find_last_of(L"\\/");
                    if (slash != std::wstring::npos) {
                        exe_dir.resize(slash);
                    } else {
                        exe_dir.clear();
                    }
                }
                std::wstring vdd_dir = exe_dir.empty() ? L"drivers\\vdd" : (exe_dir + L"\\drivers\\vdd");
                for (size_t pos = 0; (pos = vdd_dir.find(L'\'', pos)) != std::wstring::npos; pos += 2) {
                    vdd_dir.replace(pos, 1, L"''");
                }
                const std::wstring ps_args =
                    L"-NoProfile -ExecutionPolicy Bypass -Command \""
                    L"$vddDir = '" +
                    vdd_dir +
                    L"'; "
                    L"$installed = $false; "
                    L"if (Test-Path $vddDir) { "
                    L"  $infs = Get-ChildItem -Path $vddDir -Filter '*.inf' -Recurse -ErrorAction SilentlyContinue; "
                    L"  if ($infs) { "
                    L"    foreach ($inf in $infs) { pnputil /add-driver $inf.FullName /install }; "
                    L"    $installed = ($LASTEXITCODE -eq 0) "
                    L"  } "
                    L"}; "
                    L"if (-not $installed -and (Get-Command winget -ErrorAction SilentlyContinue)) { "
                    L"  winget install --id VirtualDrivers.Virtual-Display-Driver -e "
                    L"--accept-package-agreements --accept-source-agreements; "
                    L"  $installed = ($LASTEXITCODE -eq 0) "
                    L"}; "
                    L"if (-not $installed) { "
                    L"  try { "
                    L"    $rel = Invoke-RestMethod 'https://api.github.com/repos/VirtualDrivers/Virtual-Display-Driver/releases/latest'; "
                    L"    $asset = $rel.assets | Where-Object { $_.name -match 'x64.*\\.zip$' -or $_.name -match 'VDD.*\\.zip$' } | Select-Object -First 1; "
                    L"    if ($asset) { "
                    L"      $zip = Join-Path $env:TEMP 'vmoni-vdd.zip'; "
                    L"      $ext = Join-Path $env:TEMP 'vmoni-vdd'; "
                    L"      Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip; "
                    L"      Expand-Archive -Path $zip -DestinationPath $ext -Force; "
                    L"      Get-ChildItem -Path $ext -Filter '*.inf' -Recurse | ForEach-Object { pnputil /add-driver $_.FullName /install }; "
                    L"      $installed = ($LASTEXITCODE -eq 0) "
                    L"    } "
                    L"  } catch { Write-Warning $_ } "
                    L"}; "
                    L"if (-not $installed) { Start-Process 'https://github.com/VirtualDrivers/Virtual-Display-Driver/releases' }; "
                    L"Read-Host 'Press Enter to close'\"";
                HINSTANCE res = ShellExecuteW(nullptr, L"runas", L"powershell.exe", ps_args.c_str(), nullptr, SW_SHOWNORMAL);
                if (reinterpret_cast<INT_PTR>(res) <= 32) {
                    status_message_ = "Failed to launch elevated VDD installer (UAC cancelled or unavailable).";
                    status_is_error_ = true;
                } else {
                    status_message_ = "Launched elevated VDD installer; click 'Re-run Pre-flight' once finished.";
                    status_is_error_ = false;
                }
            }
        }
#endif

        for (const auto &chk : preflight_checks_) {
            const ImVec4 col =
                chk.passed ? ImVec4(0.40f, 0.88f, 0.52f, 1.0f)
                           : (chk.required ? ImVec4(1.0f, 0.38f, 0.38f, 1.0f) : ImVec4(0.98f, 0.80f, 0.32f, 1.0f));
            ImGui::TextColored(col, "[%s] %s%s: %s", chk.passed ? "PASS" : (chk.required ? "FAIL" : "WARN"),
                               chk.name.c_str(), chk.required ? " (required)" : "", chk.message.c_str());
            if (!chk.passed && !chk.action_hint.empty()) {
                ImGui::Indent();
                ImGui::TextDisabled("Hint: %s", chk.action_hint.c_str());
                ImGui::Unindent();
            }
        }
    }
}

void AppUI::render_imgui_system_monitor_section() {
    if (!ImGui::CollapsingHeader("System Monitor (CPU / RAM / GPU)", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }

    auto usage_color = [](float pct) -> ImVec4 {
        if (pct >= 85.0f) {
            return ImVec4(0.92f, 0.28f, 0.28f, 1.0f);
        }
        if (pct >= 60.0f) {
            return ImVec4(0.94f, 0.72f, 0.22f, 1.0f);
        }
        return ImVec4(0.26f, 0.76f, 0.46f, 1.0f);
    };

    if (ImGui::BeginTable("SysMonTable", 3, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();

        // Column 0: CPU
        ImGui::TableSetColumnIndex(0);
        {
            const float cpu = std::clamp(sys_metrics_.cpu_percent, 0.0f, 100.0f);
            char overlay[64];
            std::snprintf(overlay, sizeof(overlay), "CPU: %.1f%%", cpu);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, usage_color(cpu));
            ImGui::ProgressBar(cpu / 100.0f, ImVec2(-1.0f, 18.0f), overlay);
            ImGui::PopStyleColor();
            ImGui::PlotLines("##cpu_hist", cpu_history_.data(), static_cast<int>(cpu_history_.size()),
                             static_cast<int>(history_offset_), nullptr, 0.0f, 100.0f, ImVec2(-1.0f, 34.0f));
            if (!sys_metrics_.cpu_core_percents.empty()) {
                const int core_count = static_cast<int>(sys_metrics_.cpu_core_percents.size());
                const int cols = (core_count >= 8) ? 4 : (core_count >= 4 ? 2 : 1);
                if (ImGui::BeginTable("CpuCoresGrid", cols, ImGuiTableFlags_SizingStretchSame)) {
                    for (int c = 0; c < core_count; ++c) {
                        if (c % cols == 0) {
                            ImGui::TableNextRow();
                        }
                        ImGui::TableSetColumnIndex(c % cols);
                        const float pct =
                            std::clamp(sys_metrics_.cpu_core_percents[static_cast<size_t>(c)], 0.0f, 100.0f);
                        char clabel[32];
                        std::snprintf(clabel, sizeof(clabel), "C%d %.0f%%", c, pct);
                        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, usage_color(pct));
                        ImGui::ProgressBar(pct / 100.0f, ImVec2(-1.0f, 13.0f), clabel);
                        ImGui::PopStyleColor();
                    }
                    ImGui::EndTable();
                }
            }
        }

        // Column 1: RAM
        ImGui::TableSetColumnIndex(1);
        {
            const float ram = std::clamp(sys_metrics_.ram_percent, 0.0f, 100.0f);
            char overlay[96];
            std::snprintf(overlay, sizeof(overlay), "RAM: %.1f / %.1f GB (%.1f%%)",
                          static_cast<double>(sys_metrics_.ram_used_mb) / 1024.0,
                          static_cast<double>(sys_metrics_.ram_total_mb) / 1024.0, ram);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, usage_color(ram));
            ImGui::ProgressBar(ram / 100.0f, ImVec2(-1.0f, 18.0f), overlay);
            ImGui::PopStyleColor();
            ImGui::PlotLines("##ram_hist", ram_history_.data(), static_cast<int>(ram_history_.size()),
                             static_cast<int>(history_offset_), nullptr, 0.0f, 100.0f, ImVec2(-1.0f, 34.0f));
        }

        // Column 2: GPU(s)
        ImGui::TableSetColumnIndex(2);
        {
            if (sys_metrics_.gpus.empty()) {
                ImGui::TextDisabled("GPU telemetry unavailable");
            } else {
                for (size_t i = 0; i < sys_metrics_.gpus.size(); ++i) {
                    const auto &g = sys_metrics_.gpus[i];
                    const float util =
                        (g.utilization_percent >= 0.0f) ? std::clamp(g.utilization_percent, 0.0f, 100.0f) : 0.0f;
                    char overlay[128];
                    if (g.utilization_percent >= 0.0f) {
                        if (g.vram_total_mb > 0 && g.temperature_c >= 0) {
                            std::snprintf(overlay, sizeof(overlay), "%.0f%% | %llu/%llu MB | %dC", util,
                                          static_cast<unsigned long long>(g.vram_used_mb),
                                          static_cast<unsigned long long>(g.vram_total_mb), g.temperature_c);
                        } else if (g.vram_total_mb > 0) {
                            std::snprintf(overlay, sizeof(overlay), "%.0f%% | %llu/%llu MB", util,
                                          static_cast<unsigned long long>(g.vram_used_mb),
                                          static_cast<unsigned long long>(g.vram_total_mb));
                        } else if (g.temperature_c >= 0) {
                            std::snprintf(overlay, sizeof(overlay), "%.0f%% | %dC", util, g.temperature_c);
                        } else {
                            std::snprintf(overlay, sizeof(overlay), "%.0f%%", util);
                        }
                    } else {
                        std::snprintf(overlay, sizeof(overlay), "N/A");
                    }
                    ImGui::TextUnformatted(g.name.c_str());
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, usage_color(util));
                    ImGui::ProgressBar(util / 100.0f, ImVec2(-1.0f, 16.0f), overlay);
                    ImGui::PopStyleColor();
                }
            }
        }

        ImGui::EndTable();
    }
}

void AppUI::render_imgui_display_creator_section() {
    if (skeuo::BeginRackModule("CreateDisplayRack", "Display Generator", ImVec2(0, 0),
                               skeuo::Palette::LedCyan, true)) {
        ImGui::InputText("Name", new_name_buf_.data(), new_name_buf_.size());

        ImGui::TextColored(ImVec4(0.62f, 0.65f, 0.71f, 1.0f), "Presets:");
        ImGui::SameLine();
        if (skeuo::TactileButton("1080p", ImVec2(64.0f, 24.0f), IM_COL32(50, 58, 70, 255),
                                 new_width_ == 1920 && new_height_ == 1080)) {
            new_width_ = 1920;
            new_height_ = 1080;
        }
        ImGui::SameLine();
        if (skeuo::TactileButton("1440p", ImVec2(64.0f, 24.0f), IM_COL32(50, 58, 70, 255),
                                 new_width_ == 2560 && new_height_ == 1440)) {
            new_width_ = 2560;
            new_height_ = 1440;
        }
        ImGui::SameLine();
        if (skeuo::TactileButton("4K", ImVec2(54.0f, 24.0f), IM_COL32(50, 58, 70, 255),
                                 new_width_ == 3840 && new_height_ == 2160)) {
            new_width_ = 3840;
            new_height_ = 2160;
        }
        ImGui::SameLine();
        if (skeuo::TactileButton("Ultrawide", ImVec2(82.0f, 24.0f), IM_COL32(50, 58, 70, 255),
                                 new_width_ == 3440 && new_height_ == 1440)) {
            new_width_ = 3440;
            new_height_ = 1440;
        }

        ImGui::SetNextItemWidth(130.0f);
        ImGui::InputInt("Width", &new_width_, 16, 128);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(130.0f);
        ImGui::InputInt("Height", &new_height_, 16, 128);

        static const char *kRefreshItems[] = {"60 Hz", "120 Hz", "144 Hz", "Custom"};
        ImGui::SetNextItemWidth(130.0f);
        ImGui::Combo("Refresh", &new_refresh_preset_, kRefreshItems, 4);
        if (new_refresh_preset_ == 3) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f);
            ImGui::InputInt("Custom Hz", &new_custom_refresh_hz_, 1, 10);
        }

        ImGui::SetNextItemWidth(130.0f);
        ImGui::SliderFloat("Scale", &new_scale_, 0.5f, 3.0f, "%.2fx");
        ImGui::SameLine();
        ImGui::Checkbox("Temporary Primary", &new_temp_primary_);

        static const char *kModeItems[] = {"Isolated App Display (wlroots + Interactive Viewer)",
                                           "OS Extended Monitor (3rd Monitor - Auto: GNOME/Hyprland/Sway/VKMS)"};
        ImGui::Combo("Display Mode", &new_display_mode_, kModeItems, 2);

        if (new_display_mode_ == 0 && gpus_.size() > 1) {
            const char *gpu_preview = (new_gpu_idx_ > 0 && new_gpu_idx_ <= static_cast<int>(gpus_.size()))
                                          ? gpus_[static_cast<size_t>(new_gpu_idx_ - 1)].name.c_str()
                                          : "Auto (Recommended - Mesa/GLAMOR)";
            if (ImGui::BeginCombo("Compositor GPU", gpu_preview)) {
                if (ImGui::Selectable("Auto (Recommended - Mesa/GLAMOR)", new_gpu_idx_ == 0)) {
                    new_gpu_idx_ = 0;
                }
                for (int i = 0; i < static_cast<int>(gpus_.size()); ++i) {
                    const bool sel = (new_gpu_idx_ == i + 1);
                    if (ImGui::Selectable(gpus_[static_cast<size_t>(i)].name.c_str(), sel)) {
                        new_gpu_idx_ = i + 1;
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        }

        ImGui::Spacing();
        if (skeuo::TactileButton("Create Virtual Display", ImVec2(210.0f, 30.0f), IM_COL32(38, 128, 78, 255))) {
            create_virtual_display();
        }
    }
    skeuo::EndRackModule();
}

void AppUI::render_imgui_display_list_section() {
    if (skeuo::BeginRackModule("ActiveDisplaysRack", "Active Virtual Displays", ImVec2(0, 0),
                               displays_.empty() ? skeuo::Palette::LedOff : skeuo::Palette::LedGreen,
                               !displays_.empty())) {
        if (displays_.empty()) {
            ImGui::TextColored(ImVec4(0.62f, 0.65f, 0.71f, 1.0f),
                               "No virtual displays active. Choose a preset above and press Create Virtual Display.");
            skeuo::EndRackModule();
            return;
        }

        // Copy list to allow mutation inside loop safely.
        const auto snapshot = displays_;
        for (const auto &d : snapshot) {
            const DisplayId &id = d.config.id;
            ImGui::PushID(id.c_str());
            ImGui::BeginChild(("card_" + id).c_str(), ImVec2(0.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

            ImGui::Text("%s (%s) - %ux%u @ %uHz (%.2fx) [%s | %s]", d.config.name.c_str(), id.c_str(),
                        d.config.resolution.width, d.config.resolution.height, d.config.resolution.refresh_hz,
                        d.config.resolution.scale,
                        d.config.mode == DisplayMode::ExtendedOS ? "Extended OS" : "Isolated",
                        display_state_label(d.state));
            if (!d.native_handle.empty() || !d.status_message.empty()) {
                ImGui::TextDisabled("Handle: %s | %s", d.native_handle.empty() ? "-" : d.native_handle.c_str(),
                                    d.status_message.c_str());
            }

            // Viewer controls + FPS/latency readout
            auto viewer_it = viewers_.find(id);
            const bool viewer_open = (viewer_it != viewers_.end() && viewer_it->second && viewer_it->second->is_open());

            if (ImGui::Button(viewer_open ? "Close Viewer" : "Open Interactive Viewer")) {
                toggle_viewer(d);
            }
            if (viewer_open) {
                ViewerWindow *vw = viewer_it->second.get();
                ImGui::SameLine();
                bool locked = vw->is_pointer_locked();
                if (ImGui::Checkbox("Pointer Lock", &locked)) {
                    vw->set_pointer_lock(locked);
                }
                ImGui::SameLine();
                bool overlay = vw->show_overlay();
                if (ImGui::Checkbox("FPS Overlay", &overlay)) {
                    vw->set_show_overlay(overlay);
                }
                const ViewerStats st = vw->stats();
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "Viewer Live: %.1f FPS | %.2f ms | Frames: %llu",
                                   st.fps, st.latency_ms, static_cast<unsigned long long>(st.total_frames));
            }

            // Inline resolution editor
            ResolutionDraft &draft = edit_drafts_[id];
            ImGui::SetNextItemWidth(85.0f);
            ImGui::InputInt("W", &draft.width, 0, 0);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(85.0f);
            ImGui::InputInt("H", &draft.height, 0, 0);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70.0f);
            ImGui::InputInt("Hz", &draft.refresh_hz, 0, 0);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70.0f);
            ImGui::InputFloat("Scale", &draft.scale, 0.0f, 0.0f, "%.2f");
            ImGui::SameLine();
            if (ImGui::Button("Apply")) {
                apply_display_resolution(id, draft);
            }

            bool temp_primary = d.config.temporary_primary;
            if (ImGui::Checkbox("Temporary Primary", &temp_primary)) {
                toggle_temporary_primary(id, temp_primary);
            }
            ImGui::SameLine();
            if (skeuo::TactileButton("Destroy", ImVec2(90.0f, 24.0f), IM_COL32(165, 42, 42, 255))) {
                ImGui::EndChild();
                ImGui::PopID();
                destroy_virtual_display(id);
                break;
            }

            ImGui::EndChild();
            ImGui::PopID();
        }
    }
    skeuo::EndRackModule();
}

void AppUI::render_imgui_startup_config_section() {
    const bool active_led = startup_registered_ || startup_cfg_.auto_restore_displays;
    const ImU32 led_col = startup_registered_ ? skeuo::Palette::LedGreen : skeuo::Palette::LedCyan;
    if (skeuo::BeginRackModule("StartupConfigRack", "Startup & Configuration", ImVec2(0, 0), led_col, active_led)) {
        ImGui::BeginDisabled(!startup_supported_);
        ImGui::Checkbox("Run at System Startup", &startup_cfg_.run_at_startup);
        ImGui::EndDisabled();
        if (!startup_supported_) {
            ImGui::SameLine();
            ImGui::TextDisabled("(unsupported in this environment)");
        }

        ImGui::Checkbox("Restore Virtual Displays on Launch", &startup_cfg_.auto_restore_displays);
        ImGui::Checkbox("Auto-Open Interactive Viewers on Restore", &startup_cfg_.auto_open_viewers);
        ImGui::Checkbox("Auto-Launch Saved App on Restore", &startup_cfg_.auto_launch_presets);

        ImGui::Spacing();
        if (skeuo::TactileButton("Save Configuration", ImVec2(190.0f, 30.0f), IM_COL32(38, 128, 78, 255))) {
            save_configuration(true, false);
        }
        ImGui::SameLine();
        if (skeuo::TactileButton("Reload Saved", ImVec2(130.0f, 30.0f), IM_COL32(50, 58, 70, 255))) {
            load_and_apply_configuration();
        }

        ImGui::TextDisabled("Config: %s", config_path_.string().c_str());
        if (startup_supported_ && backend_.startup) {
            const auto entry_path = backend_.startup->startup_entry_path();
            if (!entry_path.empty()) {
                ImGui::TextDisabled("Startup: %s (%s)", entry_path.string().c_str(),
                                    startup_registered_ ? "Enabled" : "Disabled");
            } else {
                ImGui::TextDisabled("Startup: %s", startup_registered_ ? "Enabled" : "Disabled");
            }
        }
    }
    skeuo::EndRackModule();
}

void AppUI::render_imgui_app_launcher_section() {
    if (skeuo::BeginRackModule("AppLauncherRack", "Application Launcher", ImVec2(0, 0),
                               displays_.empty() ? skeuo::Palette::LedOff : skeuo::Palette::LedAmber,
                               !displays_.empty())) {
        ImGui::InputText("Executable", app_exec_buf_.data(), app_exec_buf_.size());
        ImGui::InputText("Arguments", app_args_buf_.data(), app_args_buf_.size());
        ImGui::InputText("Working Dir", app_workdir_buf_.data(), app_workdir_buf_.size());

        if (!displays_.empty()) {
            const int idx = std::clamp(selected_display_idx_, 0, static_cast<int>(displays_.size()) - 1);
            const std::string preview = displays_[static_cast<size_t>(idx)].config.name + " (" +
                                        displays_[static_cast<size_t>(idx)].config.id + ")";
            if (ImGui::BeginCombo("Target Display", preview.c_str())) {
                for (int i = 0; i < static_cast<int>(displays_.size()); ++i) {
                    const bool is_sel = (i == idx);
                    const std::string label = displays_[static_cast<size_t>(i)].config.name + " (" +
                                              displays_[static_cast<size_t>(i)].config.id + ")";
                    if (ImGui::Selectable(label.c_str(), is_sel)) {
                        selected_display_idx_ = i;
                    }
                    if (is_sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        } else {
            ImGui::TextDisabled("Target Display: (create a virtual display first)");
        }

        if (!gpus_.empty()) {
            std::string app_gpu_preview = "Auto (System Default)";
            if (launch_gpu_idx_ > 0 && launch_gpu_idx_ <= static_cast<int>(gpus_.size())) {
                const auto &g = gpus_[static_cast<size_t>(launch_gpu_idx_ - 1)];
                app_gpu_preview = g.name + (g.is_discrete ? " [PRIME Offload]" : "");
            }
            if (ImGui::BeginCombo("App / Game GPU", app_gpu_preview.c_str())) {
                if (ImGui::Selectable("Auto (System Default)", launch_gpu_idx_ == 0)) {
                    launch_gpu_idx_ = 0;
                }
                for (int i = 0; i < static_cast<int>(gpus_.size()); ++i) {
                    const auto &g = gpus_[static_cast<size_t>(i)];
                    const std::string label = g.name + (g.is_discrete ? " [PRIME Offload]" : "");
                    const bool sel = (launch_gpu_idx_ == i + 1);
                    if (ImGui::Selectable(label.c_str(), sel)) {
                        launch_gpu_idx_ = i + 1;
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        }

        ImGui::Checkbox("Set Virtual Display as Temporary Primary", &launch_temp_primary_);

        ImGui::BeginDisabled(displays_.empty());
        if (skeuo::TactileButton("Launch Application", ImVec2(190.0f, 30.0f), IM_COL32(46, 114, 178, 255))) {
            launch_application();
        }
        ImGui::EndDisabled();

        ImGui::Separator();
        ImGui::Text("Launched Processes (%zu)", launched_processes_.size());
        for (const auto &proc : launched_processes_) {
            ImGui::PushID(static_cast<int>(proc.pid));
            ImGui::Text("PID %llu | %s -> %s [%s]", static_cast<unsigned long long>(proc.pid), proc.executable.c_str(),
                        proc.target_display.c_str(), proc.running ? "Running" : "Exited");
            if (proc.running) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Terminate")) {
                    terminate_process(proc.pid);
                }
            }
            ImGui::PopID();
        }
    }
    skeuo::EndRackModule();
}

#else

void AppUI::render_imgui_dashboard() {}
void AppUI::render_imgui_preflight_section() {}
void AppUI::render_imgui_system_monitor_section() {}
void AppUI::render_imgui_display_creator_section() {}
void AppUI::render_imgui_display_list_section() {}
void AppUI::render_imgui_startup_config_section() {}
void AppUI::render_imgui_app_launcher_section() {}

#endif // VMONI_USE_IMGUI_SDL3

void AppUI::render_fallback_dashboard() {
    fallback_buttons_.clear();

    SDL_SetRenderDrawColor(renderer_, 18, 22, 30, 255);
    SDL_RenderClear(renderer_);

    auto add_button = [&](float x, float y, float w, float h, std::string label, std::string action_id,
                          SDL_Color bg = {42, 64, 98, 255}, SDL_Color border = {95, 145, 215, 255}) {
        FallbackButton btn{};
        btn.rect = SDL_FRect{x, y, w, h};
        btn.label = std::move(label);
        btn.bg = bg;
        btn.border = border;
        btn.action_id = std::move(action_id);
        fallback_buttons_.push_back(std::move(btn));
    };

    const std::string backend_name = backend_.display ? backend_.display->backend_name() : "None";

    // Header
    SDL_SetRenderDrawColor(renderer_, 235, 242, 255, 255);
    std::string header = "v-moni Control Dashboard (SDL3 Native UI) | Backend: " + backend_name;
    SDL_RenderDebugText(renderer_, 20.0f, 18.0f, header.c_str());

    add_button(760.0f, 10.0f, 330.0f, 28.0f, "[R] Emergency Reset All Virtual Displays", "emergency_reset",
               {150, 34, 34, 255}, {225, 80, 80, 255});

    // Pre-flight section
    float y = 54.0f;
    SDL_SetRenderDrawColor(renderer_, 150, 195, 255, 255);
    SDL_RenderDebugText(renderer_, 20.0f, y, "=== Pre-Flight Checks ===");
    add_button(250.0f, y - 6.0f, 150.0f, 22.0f, "[F] Re-run", "rerun_preflight");
    y += 22.0f;

    if (preflight_checks_.empty()) {
        SDL_SetRenderDrawColor(renderer_, 170, 175, 190, 255);
        SDL_RenderDebugText(renderer_, 28.0f, y, "No pre-flight checks reported.");
        y += 18.0f;
    } else {
        for (const auto &chk : preflight_checks_) {
            if (chk.passed) {
                SDL_SetRenderDrawColor(renderer_, 110, 225, 135, 255);
            } else if (chk.required) {
                SDL_SetRenderDrawColor(renderer_, 255, 110, 110, 255);
            } else {
                SDL_SetRenderDrawColor(renderer_, 250, 205, 95, 255);
            }
            const std::string line = std::string(chk.passed ? "[PASS] " : (chk.required ? "[FAIL] " : "[WARN] ")) +
                                     chk.name + ": " + chk.message;
            SDL_RenderDebugText(renderer_, 28.0f, y, line.c_str());
            y += 16.0f;
            if (!chk.passed && !chk.action_hint.empty()) {
                SDL_SetRenderDrawColor(renderer_, 175, 185, 205, 255);
                const std::string hint = "  Hint: " + chk.action_hint;
                SDL_RenderDebugText(renderer_, 36.0f, y, hint.c_str());
                y += 16.0f;
            }
        }
    }

    // Virtual Display Creator
    y += 10.0f;
    SDL_SetRenderDrawColor(renderer_, 150, 195, 255, 255);
    SDL_RenderDebugText(renderer_, 20.0f, y, "=== Virtual Display Creator ===");
    y += 20.0f;

    const int cur_hz = (new_refresh_preset_ >= 0 && new_refresh_preset_ < 3) ? kRefreshPresets[new_refresh_preset_]
                                                                             : new_custom_refresh_hz_;
    char cfg_line[180];
    std::snprintf(cfg_line, sizeof(cfg_line), "Config: %dx%d @ %dHz | Scale %.2fx | Temp Primary: %s", new_width_,
                  new_height_, cur_hz, new_scale_, new_temp_primary_ ? "ON" : "OFF");
    SDL_SetRenderDrawColor(renderer_, 220, 230, 245, 255);
    SDL_RenderDebugText(renderer_, 28.0f, y, cfg_line);
    y += 22.0f;

    add_button(28.0f, y, 100.0f, 26.0f, "1080p", "preset_1080p");
    add_button(136.0f, y, 100.0f, 26.0f, "1440p", "preset_1440p");
    add_button(244.0f, y, 100.0f, 26.0f, "4K", "preset_4k");
    add_button(356.0f, y, 76.0f, 26.0f, "60Hz", "hz_60");
    add_button(440.0f, y, 76.0f, 26.0f, "120Hz", "hz_120");
    add_button(524.0f, y, 76.0f, 26.0f, "144Hz", "hz_144");
    add_button(616.0f, y, 220.0f, 26.0f, "[C] Create Virtual Display", "create_display", {36, 110, 74, 255},
               {90, 200, 135, 255});
    y += 40.0f;

    // Active Virtual Displays
    SDL_SetRenderDrawColor(renderer_, 150, 195, 255, 255);
    SDL_RenderDebugText(renderer_, 20.0f, y, "=== Active Virtual Displays ===");
    y += 20.0f;

    if (displays_.empty()) {
        SDL_SetRenderDrawColor(renderer_, 165, 175, 190, 255);
        SDL_RenderDebugText(renderer_, 28.0f, y, "No virtual displays active. Press [C] or click Create.");
        y += 24.0f;
    } else {
        for (size_t i = 0; i < displays_.size(); ++i) {
            const auto &d = displays_[i];
            const bool is_sel = (static_cast<int>(i) == selected_display_idx_);
            const auto v_it = viewers_.find(d.config.id);
            const bool v_open = (v_it != viewers_.end() && v_it->second && v_it->second->is_open());

            char dline[220];
            std::snprintf(dline, sizeof(dline), "%s %s (%s) %ux%u@%uHz %.2fx [%s]", is_sel ? ">" : " ",
                          d.config.name.c_str(), d.config.id.c_str(), d.config.resolution.width,
                          d.config.resolution.height, d.config.resolution.refresh_hz, d.config.resolution.scale,
                          display_state_label(d.state));
            SDL_SetRenderDrawColor(renderer_, is_sel ? 255 : 215, is_sel ? 235 : 225, is_sel ? 140 : 240, 255);
            SDL_RenderDebugText(renderer_, 24.0f, y + 6.0f, dline);

            add_button(510.0f, y, 135.0f, 24.0f, v_open ? "Close Viewer" : "Open Viewer",
                       "toggle_viewer:" + d.config.id);
            if (v_open) {
                const bool locked = v_it->second->is_pointer_locked();
                add_button(653.0f, y, 120.0f, 24.0f, locked ? "Unlock Ptr" : "Lock Ptr", "toggle_lock:" + d.config.id);
                const ViewerStats st = v_it->second->stats();
                char sbuf[64];
                std::snprintf(sbuf, sizeof(sbuf), "%.0f FPS/%.1fms", st.fps, st.latency_ms);
                SDL_SetRenderDrawColor(renderer_, 120, 210, 255, 255);
                SDL_RenderDebugText(renderer_, 782.0f, y + 6.0f, sbuf);
            }
            add_button(920.0f, y, 100.0f, 24.0f, "Destroy", "destroy:" + d.config.id, {130, 38, 38, 255},
                       {210, 90, 90, 255});
            y += 30.0f;
        }
    }

    // App Launcher
    y += 12.0f;
    SDL_SetRenderDrawColor(renderer_, 150, 195, 255, 255);
    SDL_RenderDebugText(renderer_, 20.0f, y, "=== App Launcher ===");
    y += 20.0f;

    std::string launch_info = std::string("Executable: ") + app_exec_buf_.data() +
                              " | Temp Primary: " + (launch_temp_primary_ ? "ON" : "OFF");
    SDL_SetRenderDrawColor(renderer_, 220, 230, 245, 255);
    SDL_RenderDebugText(renderer_, 28.0f, y + 6.0f, launch_info.c_str());
    add_button(480.0f, y, 175.0f, 26.0f, "Toggle Temp Primary", "toggle_launch_primary");
    add_button(665.0f, y, 180.0f, 26.0f, "[L] Launch on Selected", "launch_app", {42, 96, 145, 255},
               {105, 175, 240, 255});
    add_button(855.0f, y, 130.0f, 26.0f, "Save Config", "save_config", {36, 110, 74, 255}, {90, 200, 135, 255});
    add_button(995.0f, y, 105.0f, 26.0f, startup_cfg_.run_at_startup ? "Startup:ON" : "Startup:OFF", "toggle_startup");
    y += 36.0f;

    for (const auto &proc : launched_processes_) {
        char pbuf[180];
        std::snprintf(pbuf, sizeof(pbuf), "PID %llu | %s -> %s [%s]", static_cast<unsigned long long>(proc.pid),
                      proc.executable.c_str(), proc.target_display.c_str(), proc.running ? "Running" : "Exited");
        SDL_SetRenderDrawColor(renderer_, 200, 215, 230, 255);
        SDL_RenderDebugText(renderer_, 28.0f, y + 5.0f, pbuf);
        if (proc.running) {
            add_button(520.0f, y, 110.0f, 22.0f, "Terminate", "terminate:" + std::to_string(proc.pid),
                       {130, 38, 38, 255}, {210, 90, 90, 255});
        }
        y += 28.0f;
    }

    // Draw all buttons
    for (const auto &btn : fallback_buttons_) {
        SDL_SetRenderDrawColor(renderer_, btn.bg.r, btn.bg.g, btn.bg.b, btn.bg.a);
        SDL_RenderFillRect(renderer_, &btn.rect);
        SDL_SetRenderDrawColor(renderer_, btn.border.r, btn.border.g, btn.border.b, btn.border.a);
        SDL_RenderRect(renderer_, &btn.rect);
        SDL_SetRenderDrawColor(renderer_, 240, 245, 255, 255);
        SDL_RenderDebugText(renderer_, btn.rect.x + 8.0f, btn.rect.y + 8.0f, btn.label.c_str());
    }

    // Footer status bar
    int out_w = 1120;
    int out_h = 760;
    SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    const SDL_FRect bar{0.0f, static_cast<float>(out_h) - 34.0f, static_cast<float>(out_w), 34.0f};
    SDL_SetRenderDrawColor(renderer_, 12, 15, 22, 255);
    SDL_RenderFillRect(renderer_, &bar);

    if (status_is_error_) {
        SDL_SetRenderDrawColor(renderer_, 255, 110, 110, 255);
    } else {
        SDL_SetRenderDrawColor(renderer_, 135, 230, 160, 255);
    }
    SDL_RenderDebugText(renderer_, 16.0f, bar.y + 12.0f, status_message_.c_str());

    SDL_RenderPresent(renderer_);
}

void AppUI::handle_fallback_click(float x, float y) {
    int win_w = 0;
    int win_h = 0;
    int out_w = 0;
    int out_h = 0;
    SDL_GetWindowSize(window_, &win_w, &win_h);
    SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    if (win_w > 0 && win_h > 0 && out_w > 0 && out_h > 0) {
        x *= static_cast<float>(out_w) / static_cast<float>(win_w);
        y *= static_cast<float>(out_h) / static_cast<float>(win_h);
    }

    const auto buttons_copy = fallback_buttons_;
    for (const auto &btn : buttons_copy) {
        if (x >= btn.rect.x && x <= btn.rect.x + btn.rect.w && y >= btn.rect.y && y <= btn.rect.y + btn.rect.h) {
            execute_fallback_action(btn.action_id);
            return;
        }
    }
}

void AppUI::handle_fallback_key(const SDL_KeyboardEvent &key) {
    switch (key.key) {
    case SDLK_Q:
    case SDLK_ESCAPE:
        running_ = false;
        break;
    case SDLK_C:
        create_virtual_display();
        break;
    case SDLK_F:
        run_preflight();
        set_status("Pre-flight checks refreshed.", false);
        break;
    case SDLK_R:
        emergency_reset_all_displays();
        break;
    case SDLK_L:
        launch_application();
        break;
    case SDLK_V:
        if (!displays_.empty()) {
            const int idx = std::clamp(selected_display_idx_, 0, static_cast<int>(displays_.size()) - 1);
            toggle_viewer(displays_[static_cast<size_t>(idx)]);
        }
        break;
    case SDLK_UP:
        if (!displays_.empty()) {
            selected_display_idx_ = std::max(0, selected_display_idx_ - 1);
        }
        break;
    case SDLK_DOWN:
        if (!displays_.empty()) {
            selected_display_idx_ = std::min(static_cast<int>(displays_.size()) - 1, selected_display_idx_ + 1);
        }
        break;
    default:
        break;
    }
}

void AppUI::execute_fallback_action(const std::string &action_id) {
    if (action_id == "emergency_reset") {
        emergency_reset_all_displays();
    } else if (action_id == "rerun_preflight") {
        run_preflight();
        set_status("Pre-flight checks refreshed.", false);
    } else if (action_id == "preset_1080p") {
        new_width_ = 1920;
        new_height_ = 1080;
    } else if (action_id == "preset_1440p") {
        new_width_ = 2560;
        new_height_ = 1440;
    } else if (action_id == "preset_4k") {
        new_width_ = 3840;
        new_height_ = 2160;
    } else if (action_id == "hz_60") {
        new_refresh_preset_ = 0;
    } else if (action_id == "hz_120") {
        new_refresh_preset_ = 1;
    } else if (action_id == "hz_144") {
        new_refresh_preset_ = 2;
    } else if (action_id == "create_display") {
        create_virtual_display();
    } else if (action_id == "toggle_launch_primary") {
        launch_temp_primary_ = !launch_temp_primary_;
    } else if (action_id == "launch_app") {
        launch_application();
    } else if (action_id == "save_config") {
        save_configuration(true, false);
    } else if (action_id == "toggle_startup") {
        startup_cfg_.run_at_startup = !startup_cfg_.run_at_startup;
        save_configuration(true, false);
    } else if (action_id.rfind("toggle_viewer:", 0) == 0) {
        const DisplayId id = action_id.substr(std::strlen("toggle_viewer:"));
        for (const auto &d : displays_) {
            if (d.config.id == id) {
                toggle_viewer(d);
                break;
            }
        }
    } else if (action_id.rfind("toggle_lock:", 0) == 0) {
        const DisplayId id = action_id.substr(std::strlen("toggle_lock:"));
        if (auto it = viewers_.find(id); it != viewers_.end() && it->second) {
            it->second->toggle_pointer_lock();
        }
    } else if (action_id.rfind("destroy:", 0) == 0) {
        destroy_virtual_display(action_id.substr(std::strlen("destroy:")));
    } else if (action_id.rfind("terminate:", 0) == 0) {
        const uint64_t pid = std::strtoull(action_id.substr(std::strlen("terminate:")).c_str(), nullptr, 10);
        terminate_process(pid);
    }
}

} // namespace vmoni::ui
