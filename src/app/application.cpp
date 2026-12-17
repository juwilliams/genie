#include "app/application.h"

#include "core/log.h"

#include <SDL3/SDL.h>

#include <chrono>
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
    main_loop(options.max_frames);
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
    load_content();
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

void Application::main_loop(int max_frames)
{
    bool running = true;
    int frame = 0;
    Uint64 last = SDL_GetTicksNS();

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                running = false;
                break;
            case SDL_EVENT_KEY_DOWN:
                if (ev.key.key == SDLK_ESCAPE) {
                    running = false;
                }
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                m_window.on_resized(ev.window.data1, ev.window.data2);
                break;
            default:
                break;
            }
        }

        const Uint64 now = SDL_GetTicksNS();
        [[maybe_unused]] const double dt = static_cast<double>(now - last) / 1e9;
        last = now;

        // Rendering and game systems plug in here in later steps.
        SDL_Delay(1);

        ++frame;
        if (max_frames > 0 && frame >= max_frames) {
            running = false;
        }
    }
    log::info("Main loop exited after {} frames", frame);
}

void Application::shutdown()
{
    m_window.destroy();
    if (m_sdl_initialized) {
        SDL_Quit();
        m_sdl_initialized = false;
    }
    log::info("Genie shut down");
    log::close_file();
}

} // namespace genie
