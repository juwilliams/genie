#include "app/application.h"

#include "core/log.h"
#include "gfx/gl.h"

#include <SDL3/SDL.h>

#include <chrono>
#include <cstring>
#include <vector>
#include <cstdlib>
#include <string>
#include <string_view>

namespace genie {

LaunchOptions parse_command_line(int argc, char** argv)
{
    LaunchOptions opts;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            opts.config_path = argv[++i];
        } else if (arg == "--frames" && i + 1 < argc) {
            opts.max_frames = std::atoi(argv[++i]);
        } else if (arg == "--screenshot" && i + 1 < argc) {
            opts.screenshot_path = argv[++i];
        } else if (arg == "--hood" && i + 1 < argc) {
            opts.open_neighborhood = argv[++i];
        }
    }
    return opts;
}

int Application::run(const LaunchOptions& options)
{
    if (!init(options)) {
        shutdown();
        return 1;
    }
    main_loop(options);
    shutdown();
    return 0;
}

bool Application::init(const LaunchOptions& options)
{
    log::open_file("genie.log");
    log::info("Genie {} starting", GENIE_VERSION);

    std::string error;
    auto cfg = Config::load(options.config_path, error);
    if (!cfg) {
        log::error("Failed to load config: {}", error);
        log::error("Copy config.example.json to config.json and set gameDataPath to your Sims 2 install.");
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Genie",
            ("Failed to load config:\n" + error + "\n\nCopy config.example.json to config.json and set gameDataPath.").c_str(),
            nullptr);
        return false;
    }
    m_config = *cfg;

    log::Level level;
    if (log::parse_level(m_config.log_level, level)) {
        log::set_level(level);
    } else {
        log::warn("Unknown logLevel '{}', using info", m_config.log_level);
    }

    log::info("Game data path: {}", m_config.game_data_path.string());
    if (!std::filesystem::is_directory(m_config.game_data_path)) {
        log::warn("Game data path does not exist or is not a folder; content loading will fail in later steps.");
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        log::error("SDL_Init failed: {}", SDL_GetError());
        return false;
    }
    m_sdl_initialized = true;
    log::info("SDL {}.{}.{} initialized, video driver: {}",
        SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
        SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetCurrentVideoDriver());

    if (!m_window.create("Genie", m_config.window, error)) {
        log::error("Failed to create window: {}", error);
        return false;
    }
    m_renderer = std::make_unique<gfx::Renderer2D>();
    if (!m_renderer->init(error)) {
        log::error("Failed to create 2D renderer: {}", error);
        return false;
    }

    load_content();

    // UI text: the game's FontStyle.ini gives sizes; glyphs come from a TrueType font.
    if (m_font_styles.load(m_config.game_data_path / "TSData" / "Res" / "UI" / "Fonts" / "FontStyle.ini")) {
        log::info("Loaded {} font styles", m_font_styles.count());
    }
    std::filesystem::path font_path = m_config.ui_font_path;
#ifdef _WIN32
    if (font_path.empty()) font_path = "C:/Windows/Fonts/arial.ttf";
#endif
    if (!font_path.empty()) {
        m_font = ui::Font::load(m_renderer.get(), font_path, error);
        if (m_font) log::info("UI font: {}", font_path.string());
        else log::warn("No UI font ({}); captions will be hidden", error);
    } else {
        log::warn("No uiFont configured; captions will be hidden");
    }

    // Main menu layout from the game's ui.package.
    constexpr ResourceKey kMainMenu{type_ids::UIScript, 0xA99D8A11, 0x49001017, 0};
    m_main_menu = std::make_unique<ui::View>(m_renderer.get(), m_resources);
    m_main_menu->set_font(m_font.get(), &m_font_styles);
    m_main_menu->set_language(static_cast<uint8_t>(m_config.language));
    if (m_main_menu->load(kMainMenu, error)) {
        m_renderer->set_logical_size(m_main_menu->width(), m_main_menu->height());
        log::info("Main menu layout: {} elements, {}x{}", m_main_menu->stats().elements,
            m_main_menu->width(), m_main_menu->height());
        // Neighborhood chooser, filled from the user's own neighborhoods.
        std::vector<std::string> failures;
        auto hoods = discover_neighborhoods(m_config.game_data_path / "TSData" / "Res" / "UserData" / "Neighborhoods",
            static_cast<uint8_t>(m_config.language), failures);
        for (auto& f : failures) log::warn("Neighborhood: {}", f);
        const size_t found = hoods.size();
        m_all_hoods = hoods;
        std::erase_if(hoods, [](const Neighborhood& n) { return !n.show_in_chooser(); });
        m_chooser = std::make_unique<NeighborhoodChooser>(m_renderer.get(), m_resources, m_font.get(), &m_font_styles);
        if (m_chooser->attach(*m_main_menu, std::move(hoods), error)) {
            log::info("Neighborhood chooser: {} of {} neighborhoods shown, {} page(s)", m_chooser->count(), found, m_chooser->page_count());
        } else {
            log::error("Neighborhood chooser unavailable: {}", error);
            m_chooser.reset();
        }
    } else {
        log::error("Could not load main menu layout {}: {}", kMainMenu, error);
    }

    m_hood_view = std::make_unique<NeighborhoodView>(m_resources);
    if (!m_hood_view->init(error)) {
        log::error("Neighborhood view unavailable: {}", error);
        m_hood_view.reset();
    }
    if (!options.open_neighborhood.empty()) {
        for (const auto& n : m_all_hoods) {
            if (n.info.prefix == options.open_neighborhood) open_neighborhood(n);
        }
    }
    return true;
}

void Application::load_content()
{
    const auto res_root = m_config.game_data_path / "TSData" / "Res";
    if (!std::filesystem::is_directory(res_root)) {
        log::warn("No TSData/Res folder under {}; skipping content index", m_config.game_data_path.string());
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::string> failures;
    m_resources.add_directory(res_root, failures);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    const auto st = m_resources.stats();
    log::info("Indexed {} packages ({} failed), {} resources, {} unique keys in {} ms",
        st.packages, st.failed_packages, st.resources, st.unique_keys, ms);
}

void Application::to_layout(float wx, float wy, float& lx, float& ly) const
{
    // Mouse events are in window points; the renderer works in drawable pixels.
    int pw = 0, ph = 0, ww = 0, wh = 0;
    m_window.drawable_size(pw, ph);
    SDL_GetWindowSize(m_window.handle(), &ww, &wh);
    const float sx = ww > 0 ? static_cast<float>(pw) / ww : 1.0f;
    const float sy = wh > 0 ? static_cast<float>(ph) / wh : 1.0f;
    lx = wx;
    ly = wy;
    if (m_renderer) m_renderer->window_to_logical(wx * sx, wy * sy, lx, ly);
}

void Application::open_neighborhood(const Neighborhood& hood)
{
    if (!m_hood_view) return;
    std::string error;
    if (m_hood_view->open(hood, error)) {
        m_screen = Screen::Neighborhood;
        SDL_SetWindowTitle(m_window.handle(), ("Genie - " + hood.info.prefix).c_str());
    } else {
        log::error("Could not open {}: {}", hood.info.prefix, error);
    }
}

void Application::on_menu_button(uint32_t id)
{
    if (m_chooser && m_chooser->on_menu_button(id)) return;
    log::info("UI button 0x{:08X} clicked", id);
}

void Application::render()
{
    int pw = 0, ph = 0;
    m_window.drawable_size(pw, ph);
    if (m_screen == Screen::Neighborhood && m_hood_view) {
        m_hood_view->draw(pw, ph);
        // Label for the lot under the cursor or the open lot.
        const std::string label = m_hood_view->status_text();
        if (!label.empty() && m_font) {
            m_renderer->begin(pw, ph);
            const float size = 16.0f;
            const float w = m_font->measure(label, size);
            m_renderer->fill_rect({8, 8, w + 16, m_font->line_height(size) + 8}, {0, 0, 0, 160});
            m_font->draw(label, 16, 12, size, {255, 255, 255, 255});
            m_renderer->flush();
        }
        return;
    }
    gl::Viewport(0, 0, pw, ph);
    gl::ClearColor(0, 0, 0, 1);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    m_renderer->begin(pw, ph);
    if (m_main_menu && m_main_menu->loaded()) {
        m_main_menu->draw();
        if (m_chooser) m_chooser->draw();
    }
    m_renderer->flush();
}

void Application::save_screenshot(const std::filesystem::path& path)
{
    int w = 0, h = 0;
    m_window.drawable_size(w, h);
    SDL_Surface* shot = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ABGR8888);
    if (!shot) {
        log::error("Screenshot failed: {}", SDL_GetError());
        return;
    }
    std::vector<uint8_t> rows(static_cast<size_t>(w) * h * 4);
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    gl::ReadPixels(0, 0, w, h, gl::RGBA, gl::UNSIGNED_BYTE, rows.data());
    // GL rows are bottom-up.
    for (int y = 0; y < h; ++y) {
        std::memcpy(static_cast<uint8_t*>(shot->pixels) + static_cast<size_t>(y) * shot->pitch,
            rows.data() + static_cast<size_t>(h - 1 - y) * w * 4, static_cast<size_t>(w) * 4);
    }
    if (SDL_SaveBMP(shot, path.string().c_str())) {
        log::info("Saved screenshot to {}", path.string());
    } else {
        log::error("Screenshot save failed: {}", SDL_GetError());
    }
    SDL_DestroySurface(shot);
}

void Application::main_loop(const LaunchOptions& options)
{
    bool running = true;
    int frame = 0;
    Uint64 last_tick = SDL_GetTicksNS();

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            float lx = 0, ly = 0;
            if (m_screen == Screen::Neighborhood && m_hood_view) {
                m_hood_view->handle_event(ev);
                if (ev.type != SDL_EVENT_QUIT && ev.type != SDL_EVENT_KEY_DOWN && ev.type != SDL_EVENT_WINDOW_RESIZED) continue;
            }
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                running = false;
                break;
            case SDL_EVENT_KEY_DOWN:
                if (ev.key.key == SDLK_ESCAPE) {
                    if (m_screen == Screen::Neighborhood && m_hood_view && m_hood_view->on_escape()) {
                        // Left the lot view; stay in the neighborhood.
                    } else if (m_screen == Screen::Neighborhood) {
                        m_screen = Screen::MainMenu;
                        SDL_SetWindowTitle(m_window.handle(), "Genie");
                    } else {
                        running = false;
                    }
                }
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                m_window.on_resized(ev.window.data1, ev.window.data2);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                to_layout(ev.motion.x, ev.motion.y, lx, ly);
                if (m_main_menu) m_main_menu->on_mouse_move(lx, ly);
                if (m_chooser) m_chooser->on_mouse_move(lx, ly);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                to_layout(ev.button.x, ev.button.y, lx, ly);
                if (ev.button.button == SDL_BUTTON_LEFT && m_main_menu) {
                    if (auto id = m_main_menu->on_mouse_down(lx, ly)) on_menu_button(*id);
                    if (m_chooser) m_chooser->on_mouse_down(lx, ly);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                to_layout(ev.button.x, ev.button.y, lx, ly);
                if (ev.button.button == SDL_BUTTON_LEFT && m_main_menu) {
                    if (auto id = m_main_menu->on_mouse_up(lx, ly)) on_menu_button(*id);
                    if (m_chooser) {
                        if (const Neighborhood* n = m_chooser->on_mouse_up(lx, ly)) {
                            log::info("Neighborhood {} selected ({})", n->info.prefix, n->package_path.string());
                            open_neighborhood(*n);
                        }
                    }
                }
                break;
            default:
                break;
            }
        }

        const Uint64 now = SDL_GetTicksNS();
        const double dt = static_cast<double>(now - last_tick) / 1e9;
        last_tick = now;
        if (m_screen == Screen::Neighborhood && m_hood_view) m_hood_view->update(dt);

        render();

        ++frame;
        const bool last = options.max_frames > 0 && frame >= options.max_frames;
        if (last && !options.screenshot_path.empty()) {
            save_screenshot(options.screenshot_path);
        }
        m_window.swap();
        if (last) {
            running = false;
        }
    }
    log::info("Main loop exited after {} frames", frame);
}

void Application::shutdown()
{
    m_hood_view.reset();
    m_chooser.reset();
    m_main_menu.reset();
    m_font.reset();
    m_renderer.reset();
    m_window.destroy();
    if (m_sdl_initialized) {
        SDL_Quit();
        m_sdl_initialized = false;
    }
    log::info("Genie shut down");
    log::close_file();
}

} // namespace genie
