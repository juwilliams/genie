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
        cfg.log_level = j.value("logLevel", cfg.log_level);
        cfg.ui_font_path = std::filesystem::path(j.value("uiFont", std::string{}));
        cfg.language = j.value("language", cfg.language);
        if (auto it = j.find("window"); it != j.end() && it->is_object()) {
            cfg.window.width = it->value("width", cfg.window.width);
            cfg.window.height = it->value("height", cfg.window.height);
            cfg.window.fullscreen = it->value("fullscreen", cfg.window.fullscreen);
        }
    } catch (const nlohmann::json::exception& e) {
        error = std::string("config has a field of the wrong type: ") + e.what();
        return std::nullopt;
    }

    if (cfg.game_data_path.empty()) {
        error = "config is missing \"gameDataPath\"";
        return std::nullopt;
    }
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

} // namespace genie
