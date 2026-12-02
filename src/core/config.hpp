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

    bool operator==(const AppLaunchPreset &) const = default;
};

struct AppConfig {
    static constexpr uint32_t kCurrentSchemaVersion = 1;
    static constexpr uint32_t kDefaultMaxDisplays = 4;

    uint32_t schema_version = kCurrentSchemaVersion;
    uint32_t max_displays = kDefaultMaxDisplays;
    std::vector<DisplayConfig> display_profiles;
    std::vector<AppLaunchPreset> app_presets;
};

class ConfigStore {
  public:
    [[nodiscard]] static std::string to_json_string(const AppConfig &config, int indent = 2);
    [[nodiscard]] static Result<AppConfig> from_json_string(std::string_view json_text);

    [[nodiscard]] static Result<void> save_to_file(const std::filesystem::path &path, const AppConfig &config);
    [[nodiscard]] static Result<AppConfig> load_from_file(const std::filesystem::path &path);
};

} // namespace vmoni
