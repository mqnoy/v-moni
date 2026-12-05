#pragma once

#include "core/result.hpp"
#include "platform/interfaces.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vmoni {

struct AppLaunchPreset {
    std::string name;
    std::string executable;
    std::vector<std::string> args;
    std::string working_dir;
    DisplayId preferred_display_id;
    bool set_temporary_primary = false;
    std::string preferred_gpu_id;

    bool operator==(const AppLaunchPreset &) const = default;
};

struct UiSettings {
    std::string display_name = "Virtual Display 1";
    int width = 1920;
    int height = 1080;
    int refresh_preset = 0; // 0=60Hz, 1=120Hz, 2=144Hz, 3=Custom
    int custom_refresh_hz = 90;
    float scale = 1.0f;
    bool temporary_primary = false;
    int display_mode = 0; // 0=IsolatedApp, 1=ExtendedOS
    std::string preferred_gpu_id;

    std::string launcher_executable;
    std::string launcher_args;
    std::string launcher_working_dir;
    bool launcher_temp_primary = false;
    std::string launcher_gpu_id;
    std::string launcher_target_display_id;

    bool operator==(const UiSettings &) const = default;
};

struct StartupConfig {
    bool run_at_startup = false;
    bool auto_restore_displays = true;
    bool auto_open_viewers = false;
    bool auto_launch_presets = false;

    bool operator==(const StartupConfig &) const = default;
};

struct AppConfig {
    static constexpr uint32_t kCurrentSchemaVersion = 2;
    static constexpr uint32_t kDefaultMaxDisplays = 4;

    uint32_t schema_version = kCurrentSchemaVersion;
    uint32_t max_displays = kDefaultMaxDisplays;
    std::vector<DisplayConfig> display_profiles;
    std::vector<AppLaunchPreset> app_presets;
    UiSettings ui_settings;
    StartupConfig startup;
};

class ConfigStore {
  public:
    [[nodiscard]] static std::filesystem::path default_config_path();

    [[nodiscard]] static std::string to_json_string(const AppConfig &config, int indent = 2);
    [[nodiscard]] static Result<AppConfig> from_json_string(std::string_view json_text);

    [[nodiscard]] static Result<void> save_to_file(const std::filesystem::path &path, const AppConfig &config);
    [[nodiscard]] static Result<AppConfig> load_from_file(const std::filesystem::path &path);
};

} // namespace vmoni
