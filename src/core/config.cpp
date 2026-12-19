#include "core/config.h"

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace genie {

std::optional<Config> Config::parse(const std::string& json_text, std::string& error)
{
    nlohmann::json j = nlohmann::json::parse(json_text, nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
    if (j.is_discarded() || !j.is_object()) {
        error = "config is not a valid JSON object";
        return std::nullopt;
    }

    Config cfg;
    try {
        cfg.game_data_path = std::filesystem::path(j.value("gameDataPath", std::string{}));
        cfg.user_data_path = std::filesystem::path(j.value("userDataPath", std::string{}));
        if (auto it = j.find("expansionPaths"); it != j.end()) {
            if (!it->is_array()) {
                error = "\"expansionPaths\" must be a list of folders";
                return std::nullopt;
            }
            for (const auto& p : *it) cfg.expansion_paths.emplace_back(p.get<std::string>());
        }
        cfg.scan_for_expansions = j.value("scanForExpansions", cfg.scan_for_expansions);
        cfg.log_level = j.value("logLevel", cfg.log_level);
        cfg.ui_font_path = std::filesystem::path(j.value("uiFont", std::string{}));
        cfg.language = j.value("language", cfg.language);
        if (j.contains("volume") && j["volume"].is_object()) {
            const auto& v = j["volume"];
            auto level = [&](const char* key, float fallback) {
                const float x = v.value(key, fallback);
                return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
            };
            cfg.volume.master = level("master", cfg.volume.master);
            cfg.volume.music = level("music", cfg.volume.music);
            cfg.volume.effects = level("effects", cfg.volume.effects);
            cfg.volume.ambience = level("ambience", cfg.volume.ambience);
            cfg.volume.voices = level("voices", cfg.volume.voices);
        }
        if (auto it = j.find("options"); it != j.end() && it->is_object()) {
            for (const auto& [name, value] : it->items()) {
                if (value.is_number()) cfg.options[name] = value.get<int>();
                else if (value.is_boolean()) cfg.options[name] = value.get<bool>() ? 1 : 0;
            }
        }
        if (auto it = j.find("window"); it != j.end() && it->is_object()) {
            cfg.window.width = it->value("width", cfg.window.width);
            cfg.window.height = it->value("height", cfg.window.height);
            cfg.window.fullscreen = it->value("fullscreen", cfg.window.fullscreen);
            cfg.window.vsync = it->value("vsync", cfg.window.vsync);
            cfg.window.max_fps = it->value("maxFps", cfg.window.max_fps);
        }
    } catch (const nlohmann::json::exception& e) {
        error = std::string("config has a field of the wrong type: ") + e.what();
        return std::nullopt;
    }

    if (cfg.game_data_path.empty()) {
        error = "config is missing \"gameDataPath\"";
        return std::nullopt;
    }
    if (cfg.window.max_fps < 0) cfg.window.max_fps = 0;
    if (cfg.window.width <= 0 || cfg.window.height <= 0) {
        error = "window width and height must be positive";
        return std::nullopt;
    }
    return cfg;
}

std::optional<Config> Config::load(const std::filesystem::path& path, std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "could not open " + path.string();
        return std::nullopt;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return parse(ss.str(), error);
}

bool Config::save_settings(const std::filesystem::path& path, std::string& error) const
{
    nlohmann::json j = nlohmann::json::object();
    if (std::ifstream in(path, std::ios::binary); in) {
        std::stringstream ss;
        ss << in.rdbuf();
        j = nlohmann::json::parse(ss.str(), nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
        if (j.is_discarded() || !j.is_object()) {
            error = path.string() + " isn't a JSON object; settings not saved";
            return false;
        }
    }
    j["volume"] = {{"master", volume.master}, {"music", volume.music}, {"effects", volume.effects},
        {"ambience", volume.ambience}, {"voices", volume.voices}};
    nlohmann::json o = nlohmann::json::object();
    for (const auto& [name, value] : options) o[name] = value;
    j["options"] = std::move(o);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "could not write " + path.string();
        return false;
    }
    out << j.dump(2) << "\n";
    return static_cast<bool>(out);
}

} // namespace genie
