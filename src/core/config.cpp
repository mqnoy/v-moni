#include "core/config.hpp"

#include <nlohmann/json.hpp>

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

json serialize_display_config(const DisplayConfig &cfg) {
    return json{
        {"id", cfg.id},
        {"name", cfg.name},
        {"resolution", serialize_resolution(cfg.resolution)},
        {"temporary_primary", cfg.temporary_primary},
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
    return preset;
}

} // namespace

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
