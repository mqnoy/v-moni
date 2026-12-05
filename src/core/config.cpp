#include "core/config.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

namespace vmoni {

namespace {

using json = nlohmann::json;

json serialize_resolution(const Resolution &res) {
    return json{
        {"width", res.width},
        {"height", res.height},
        {"refresh_hz", res.refresh_hz},
        {"scale", res.scale},
    };
}

Resolution deserialize_resolution(const json &j) {
    Resolution res;
    if (j.contains("width")) {
        res.width = j.at("width").get<uint32_t>();
    }
    if (j.contains("height")) {
        res.height = j.at("height").get<uint32_t>();
    }
    if (j.contains("refresh_hz")) {
        res.refresh_hz = j.at("refresh_hz").get<uint32_t>();
    }
    if (j.contains("scale")) {
        res.scale = j.at("scale").get<float>();
    }
    return res;
}

std::string display_mode_to_string(DisplayMode mode) {
    return mode == DisplayMode::ExtendedOS ? "extended_os" : "isolated_app";
}

DisplayMode display_mode_from_string(std::string_view s) {
    if (s == "extended_os" || s == "ExtendedOS") {
        return DisplayMode::ExtendedOS;
    }
    return DisplayMode::IsolatedApp;
}

json serialize_display_config(const DisplayConfig &cfg) {
    return json{
        {"id", cfg.id},
        {"name", cfg.name},
        {"resolution", serialize_resolution(cfg.resolution)},
        {"temporary_primary", cfg.temporary_primary},
        {"preferred_gpu_id", cfg.preferred_gpu_id},
        {"mode", display_mode_to_string(cfg.mode)},
    };
}

DisplayConfig deserialize_display_config(const json &j) {
    DisplayConfig cfg;
    if (j.contains("id")) {
        cfg.id = j.at("id").get<std::string>();
    }
    if (j.contains("name")) {
        cfg.name = j.at("name").get<std::string>();
    }
    if (j.contains("resolution")) {
        cfg.resolution = deserialize_resolution(j.at("resolution"));
    }
    if (j.contains("temporary_primary")) {
        cfg.temporary_primary = j.at("temporary_primary").get<bool>();
    }
    if (j.contains("preferred_gpu_id")) {
        cfg.preferred_gpu_id = j.at("preferred_gpu_id").get<std::string>();
    }
    if (j.contains("mode")) {
        cfg.mode = display_mode_from_string(j.at("mode").get<std::string>());
    }
    return cfg;
}

json serialize_app_preset(const AppLaunchPreset &preset) {
    return json{
        {"name", preset.name},
        {"executable", preset.executable},
        {"args", preset.args},
        {"working_dir", preset.working_dir},
        {"preferred_display_id", preset.preferred_display_id},
        {"set_temporary_primary", preset.set_temporary_primary},
        {"preferred_gpu_id", preset.preferred_gpu_id},
    };
}

AppLaunchPreset deserialize_app_preset(const json &j) {
    AppLaunchPreset preset;
    if (j.contains("name")) {
        preset.name = j.at("name").get<std::string>();
    }
    if (j.contains("executable")) {
        preset.executable = j.at("executable").get<std::string>();
    }
    if (j.contains("args")) {
        preset.args = j.at("args").get<std::vector<std::string>>();
    }
    if (j.contains("working_dir")) {
        preset.working_dir = j.at("working_dir").get<std::string>();
    }
    if (j.contains("preferred_display_id")) {
        preset.preferred_display_id = j.at("preferred_display_id").get<std::string>();
    }
    if (j.contains("set_temporary_primary")) {
        preset.set_temporary_primary = j.at("set_temporary_primary").get<bool>();
    }
    if (j.contains("preferred_gpu_id")) {
        preset.preferred_gpu_id = j.at("preferred_gpu_id").get<std::string>();
    }
    return preset;
}

json serialize_ui_settings(const UiSettings &ui) {
    return json{
        {"display_name", ui.display_name},
        {"width", ui.width},
        {"height", ui.height},
        {"refresh_preset", ui.refresh_preset},
        {"custom_refresh_hz", ui.custom_refresh_hz},
        {"scale", ui.scale},
        {"temporary_primary", ui.temporary_primary},
        {"display_mode", ui.display_mode},
        {"preferred_gpu_id", ui.preferred_gpu_id},
        {"launcher_executable", ui.launcher_executable},
        {"launcher_args", ui.launcher_args},
        {"launcher_working_dir", ui.launcher_working_dir},
        {"launcher_temp_primary", ui.launcher_temp_primary},
        {"launcher_gpu_id", ui.launcher_gpu_id},
        {"launcher_target_display_id", ui.launcher_target_display_id},
    };
}

UiSettings deserialize_ui_settings(const json &j) {
    UiSettings ui;
    if (j.contains("display_name")) {
        ui.display_name = j.at("display_name").get<std::string>();
    }
    if (j.contains("width")) {
        ui.width = j.at("width").get<int>();
    }
    if (j.contains("height")) {
        ui.height = j.at("height").get<int>();
    }
    if (j.contains("refresh_preset")) {
        ui.refresh_preset = j.at("refresh_preset").get<int>();
    }
    if (j.contains("custom_refresh_hz")) {
        ui.custom_refresh_hz = j.at("custom_refresh_hz").get<int>();
    }
    if (j.contains("scale")) {
        ui.scale = j.at("scale").get<float>();
    }
    if (j.contains("temporary_primary")) {
        ui.temporary_primary = j.at("temporary_primary").get<bool>();
    }
    if (j.contains("display_mode")) {
        ui.display_mode = j.at("display_mode").get<int>();
    }
    if (j.contains("preferred_gpu_id")) {
        ui.preferred_gpu_id = j.at("preferred_gpu_id").get<std::string>();
    }
    if (j.contains("launcher_executable")) {
        ui.launcher_executable = j.at("launcher_executable").get<std::string>();
    }
    if (j.contains("launcher_args")) {
        ui.launcher_args = j.at("launcher_args").get<std::string>();
    }
    if (j.contains("launcher_working_dir")) {
        ui.launcher_working_dir = j.at("launcher_working_dir").get<std::string>();
    }
    if (j.contains("launcher_temp_primary")) {
        ui.launcher_temp_primary = j.at("launcher_temp_primary").get<bool>();
    }
    if (j.contains("launcher_gpu_id")) {
        ui.launcher_gpu_id = j.at("launcher_gpu_id").get<std::string>();
    }
    if (j.contains("launcher_target_display_id")) {
        ui.launcher_target_display_id = j.at("launcher_target_display_id").get<std::string>();
    }
    return ui;
}

json serialize_startup_config(const StartupConfig &s) {
    return json{
        {"run_at_startup", s.run_at_startup},
        {"auto_restore_displays", s.auto_restore_displays},
        {"auto_open_viewers", s.auto_open_viewers},
        {"auto_launch_presets", s.auto_launch_presets},
    };
}

StartupConfig deserialize_startup_config(const json &j) {
    StartupConfig s;
    if (j.contains("run_at_startup")) {
        s.run_at_startup = j.at("run_at_startup").get<bool>();
    }
    if (j.contains("auto_restore_displays")) {
        s.auto_restore_displays = j.at("auto_restore_displays").get<bool>();
    }
    if (j.contains("auto_open_viewers")) {
        s.auto_open_viewers = j.at("auto_open_viewers").get<bool>();
    }
    if (j.contains("auto_launch_presets")) {
        s.auto_launch_presets = j.at("auto_launch_presets").get<bool>();
    }
    return s;
}

} // namespace

std::filesystem::path ConfigStore::default_config_path() {
#if defined(_WIN32)
    if (const char *appdata = std::getenv("APPDATA"); appdata != nullptr && appdata[0] != '\0') {
        return std::filesystem::path(appdata) / "v-moni" / "config.json";
    }
    if (const char *userprofile = std::getenv("USERPROFILE"); userprofile != nullptr && userprofile[0] != '\0') {
        return std::filesystem::path(userprofile) / ".config" / "v-moni" / "config.json";
    }
#elif defined(__APPLE__)
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / "Library" / "Application Support" / "v-moni" / "config.json";
    }
#else
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "v-moni" / "config.json";
    }
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".config" / "v-moni" / "config.json";
    }
#endif
    return std::filesystem::path("v-moni-config.json");
}

std::string ConfigStore::to_json_string(const AppConfig &config, int indent) {
    json root;
    root["schema_version"] = config.schema_version;
    root["max_displays"] = config.max_displays;

    json profiles = json::array();
    for (const auto &profile : config.display_profiles) {
        profiles.push_back(serialize_display_config(profile));
    }
    root["display_profiles"] = std::move(profiles);

    json presets = json::array();
    for (const auto &preset : config.app_presets) {
        presets.push_back(serialize_app_preset(preset));
    }
    root["app_presets"] = std::move(presets);
    root["ui_settings"] = serialize_ui_settings(config.ui_settings);
    root["startup"] = serialize_startup_config(config.startup);

    return root.dump(indent);
}

Result<AppConfig> ConfigStore::from_json_string(std::string_view json_text) {
    try {
        const json root = json::parse(json_text.begin(), json_text.end());
        if (!root.is_object()) {
            return Result<AppConfig>::err("Config JSON root must be an object");
        }

        AppConfig config;
        if (root.contains("schema_version")) {
            config.schema_version = root.at("schema_version").get<uint32_t>();
        }
        if (root.contains("max_displays")) {
            config.max_displays = root.at("max_displays").get<uint32_t>();
            if (config.max_displays == 0) {
                return Result<AppConfig>::err("max_displays must be at least 1");
            }
        }
        if (root.contains("display_profiles")) {
            const auto &arr = root.at("display_profiles");
            if (!arr.is_array()) {
                return Result<AppConfig>::err("display_profiles must be a JSON array");
            }
            config.display_profiles.reserve(arr.size());
            for (const auto &item : arr) {
                if (!item.is_object()) {
                    return Result<AppConfig>::err("Each display profile must be a JSON object");
                }
                config.display_profiles.push_back(deserialize_display_config(item));
            }
        }
        if (root.contains("app_presets")) {
            const auto &arr = root.at("app_presets");
            if (!arr.is_array()) {
                return Result<AppConfig>::err("app_presets must be a JSON array");
            }
            config.app_presets.reserve(arr.size());
            for (const auto &item : arr) {
                if (!item.is_object()) {
                    return Result<AppConfig>::err("Each app preset must be a JSON object");
                }
                config.app_presets.push_back(deserialize_app_preset(item));
            }
        }
        if (root.contains("ui_settings")) {
            if (!root.at("ui_settings").is_object()) {
                return Result<AppConfig>::err("ui_settings must be a JSON object");
            }
            config.ui_settings = deserialize_ui_settings(root.at("ui_settings"));
        }
        if (root.contains("startup")) {
            if (!root.at("startup").is_object()) {
                return Result<AppConfig>::err("startup must be a JSON object");
            }
            config.startup = deserialize_startup_config(root.at("startup"));
        }

        return Result<AppConfig>::ok(std::move(config));
    } catch (const json::exception &ex) {
        return Result<AppConfig>::err(std::string("Failed to parse config JSON: ") + ex.what());
    }
}

Result<void> ConfigStore::save_to_file(const std::filesystem::path &path, const AppConfig &config) {
    if (path.empty()) {
        return Result<void>::err("Config file path must not be empty");
    }

    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Result<void>::err("Failed to create config directory: " + ec.message());
        }
    }

    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        return Result<void>::err("Failed to open config file for writing: " + path.string());
    }

    const std::string serialized = to_json_string(config);
    ofs << serialized << '\n';
    if (!ofs.good()) {
        return Result<void>::err("Failed while writing config file: " + path.string());
    }

    return Result<void>::ok();
}

Result<AppConfig> ConfigStore::load_from_file(const std::filesystem::path &path) {
    if (path.empty()) {
        return Result<AppConfig>::err("Config file path must not be empty");
    }

    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return Result<AppConfig>::err("Failed to open config file for reading: " + path.string());
    }

    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        return Result<AppConfig>::err("Failed while reading config file: " + path.string());
    }

    return from_json_string(oss.str());
}

} // namespace vmoni
