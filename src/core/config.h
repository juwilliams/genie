#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace genie {

struct WindowConfig {
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
};

struct Config {
    // Root of the user's own Sims 2 installation. Genie reads game data from
    // here at runtime and never copies it into the repository.
    std::filesystem::path game_data_path;
    // Optional user data folder (neighborhoods, saves). Empty = auto-detect later.
    std::filesystem::path user_data_path;
    WindowConfig window;
    std::string log_level = "info";

    // Loads JSON config. Returns std::nullopt and fills `error` on failure.
    static std::optional<Config> load(const std::filesystem::path& path, std::string& error);
    static std::optional<Config> parse(const std::string& json_text, std::string& error);
};

} // namespace genie
