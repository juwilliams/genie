#pragma once

#include "content/resource_index.h"
#include "core/config.h"
#include "gfx/renderer2d.h"
#include "platform/window.h"
#include "ui/ui_view.h"
#include "app/neighborhood_chooser.h"
#include "app/neighborhood_view.h"

#include <memory>

#include <filesystem>
#include <string>
#include <vector>

namespace genie {

struct LaunchOptions {
    std::filesystem::path config_path = "config.json";
    // Exit after this many frames (0 = run until closed). Used for smoke tests.
    int max_frames = 0;
    // If set, save the last frame to this BMP file before exiting.
    std::filesystem::path screenshot_path;
    // If set (e.g. "N001"), open this neighborhood straight away.
    std::string open_neighborhood;
};

class Application {
public:
    // Returns a process exit code.
    int run(const LaunchOptions& options);

private:
    bool init(const LaunchOptions& options);
    void load_content();
    void shutdown();
    void main_loop(const LaunchOptions& options);
    void render();
    void on_menu_button(uint32_t id);
    void save_screenshot(const std::filesystem::path& path);
    void to_layout(float wx, float wy, float& lx, float& ly) const;

    Config m_config;
    Window m_window;
    ResourceIndex m_resources;
    std::unique_ptr<gfx::Renderer2D> m_renderer;
    std::unique_ptr<ui::Font> m_font;
    ui::FontStyles m_font_styles;
    std::unique_ptr<ui::View> m_main_menu;
    std::unique_ptr<NeighborhoodChooser> m_chooser;
    std::unique_ptr<NeighborhoodView> m_hood_view;
    std::vector<Neighborhood> m_all_hoods;
    enum class Screen { MainMenu, Neighborhood };
    Screen m_screen = Screen::MainMenu;
    void open_neighborhood(const Neighborhood& hood);
    bool m_sdl_initialized = false;
};

LaunchOptions parse_command_line(int argc, char** argv);

} // namespace genie
