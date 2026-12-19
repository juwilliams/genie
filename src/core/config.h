#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace genie {

struct WindowConfig {
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
    // Wait for the display's refresh before showing each frame.
    bool vsync = true;
    // Frames drawn per second at most (0 = no limit). Without a limit a fast
    // display (120 Hz and up) has genie draw every frame twice as often for no gain.
    int max_fps = 60;
};

struct Config {
    // Root of the user's own Sims 2 installation. Genie reads game data from
    // here at runtime and never copies it into the repository.
    std::filesystem::path game_data_path;
    // Expansion and stuff pack folders (each holding TSData/Res) to add to the
    // base game, for installs genie doesn't find on its own.
    std::vector<std::filesystem::path> expansion_paths;
    // Look beside the base game for packs installed there (retail discs, the
    // Ultimate and Legacy collections).
    bool scan_for_expansions = true;
    // Optional user data folder (neighborhoods, saves). Empty = auto-detect later.
    std::filesystem::path user_data_path;
    // TrueType font used for UI text until the game's own MXF fonts are supported.
    std::filesystem::path ui_font_path;
    // STR# language id (1 = US English).
    int language = 1;
    WindowConfig window;
    // Sound levels, 0..1 (0 mutes). master scales everything.
    struct Volumes {
        float master = 0.8f;
        float music = 0.6f;
        float effects = 1.0f;
        float ambience = 0.8f;
        float voices = 1.0f;
    } volume;
    // The game's Options pages (Graphics, Audio, Game, Camera): each setting by
    // name, as a choice index (0 = the first choice; Off/On are 0/1) or, for
    // sliders, 0..100. Saved under "options". Missing ones take the game's defaults.
    std::map<std::string, int> options;
    int option(const std::string& name, int fallback) const
    {
        auto it = options.find(name);
        return it == options.end() ? fallback : it->second;
    }
    std::string log_level = "info";

    // Loads JSON config. Returns std::nullopt and fills `error` on failure.
    static std::optional<Config> load(const std::filesystem::path& path, std::string& error);
    static std::optional<Config> parse(const std::string& json_text, std::string& error);
    // Writes the volumes and options into the config file at `path`, keeping
    // everything else in it as it is.
    bool save_settings(const std::filesystem::path& path, std::string& error) const;
};

} // namespace genie
