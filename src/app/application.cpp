#include "app/application.h"

#include "app/options_pages.h"
#include "content/hash.h"
#include "content/image.h"
#include "core/log.h"
#include "gfx/gl.h"
#include "gfx/lighting.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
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
        } else if (arg == "--lot" && i + 1 < argc) {
            opts.open_lot = std::atoi(argv[++i]);
        } else if (arg == "--cas") {
            opts.open_cas = true;
        } else if (arg == "--family-tree") {
            opts.open_family_tree = true;
        } else if (arg == "--lab") {
            // Bare, the lab watches whatever the Sims do; with
            // "object:Interaction" it sends a Sim to do that.
            opts.lab = i + 1 < argc && std::string_view(argv[i + 1]).rfind("--", 0) != 0 ? argv[++i] : "*";
        } else if (arg == "--lab-sim" && i + 1 < argc) {
            opts.lab_sim = std::atoi(argv[++i]);
        } else if (arg == "--lab-log" && i + 1 < argc) {
            opts.lab_log = argv[++i];
        } else if (arg == "--lab-shots" && i + 1 < argc) {
            opts.lab_shots = argv[++i];
        } else if (arg == "--lab-every" && i + 1 < argc) {
            opts.lab_every = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--lab-cancel" && i + 1 < argc) {
            opts.lab_cancel = argv[++i];
        } else if (arg == "--draw-every" && i + 1 < argc) {
            opts.draw_every = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--sweep" && i + 1 < argc) {
            opts.sweep = argv[++i];
            if (opts.lab.empty()) opts.lab = "*";
        } else if (arg == "--sweep-catalog" && i + 1 < argc) {
            opts.sweep = argv[++i];
            opts.sweep_catalog = true;
            if (opts.lab.empty()) opts.lab = "*";
        } else if (arg == "--sweep-part" && i + 1 < argc) {
            const std::string part = argv[++i];
            opts.sweep_part = std::max(1, std::atoi(part.c_str()));
            if (const auto slash = part.find('/'); slash != std::string::npos) opts.sweep_parts = std::max(1, std::atoi(part.c_str() + slash + 1));
        } else if (arg == "--sweep-from" && i + 1 < argc) {
            opts.sweep_from = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--sweep-only" && i + 1 < argc) {
            opts.sweep_only = argv[++i];
        } else if (arg == "--sweep-as" && i + 1 < argc) {
            opts.sweep_as = argv[++i];
        } else if (arg == "--sweep-socials" && i + 1 < argc) {
            opts.sweep = argv[++i];
            opts.sweep_socials = true;
            if (opts.lab.empty()) opts.lab = "*";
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
    m_config_path = options.config_path;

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
    m_cursors.load(m_install);

    // Sound: the game's own clips and music, mixed through SDL.
    m_sound = std::make_unique<SoundSystem>(m_resources, m_config.game_data_path / "TSData" / "Res" / "Sound");
    if (m_sound->open(error)) {
        // Its levels are set with the other settings (apply_settings).
        log::info("Sound on");
    } else {
        log::warn("No sound device ({}); continuing silently", error);
    }
    // The Audio page's music lists, and the song a click there plays.
    options_pages::set_music(&m_sound->music_lists(), [this](const ResourceKey& track) {
        if (m_sound) m_sound->preview(track);
    });

    // UI text: the game's FontStyle.ini names each style's face, size and
    // weight; each is drawn with that font where it's installed (the game's
    // own fonts folder first), else the nearest look-alike, else uiFont.
    std::filesystem::path font_path = m_config.ui_font_path;
#ifdef _WIN32
    if (font_path.empty()) font_path = "C:/Windows/Fonts/arial.ttf";
#endif
    if (m_font_styles.load(m_install.find_res_file(std::filesystem::path("UI") / "Fonts" / "FontStyle.ini"))) {
        log::info("Loaded {} font styles", m_font_styles.count());
        std::vector<std::filesystem::path> dirs{m_install.find_res_file(std::filesystem::path("UI") / "Fonts" / "FontStyle.ini").parent_path()};
        if (!font_path.empty()) dirs.push_back(font_path.parent_path());
#ifdef _WIN32
        if (const char* windir = std::getenv("WINDIR")) dirs.push_back(std::filesystem::path(windir) / "Fonts");
        else dirs.push_back("C:/Windows/Fonts");
        if (const char* local = std::getenv("LOCALAPPDATA")) dirs.push_back(std::filesystem::path(local) / "Microsoft" / "Windows" / "Fonts");
#elif defined(__APPLE__)
        dirs.insert(dirs.end(), {"/Library/Fonts", "/System/Library/Fonts"});
#else
        dirs.insert(dirs.end(), {"/usr/share/fonts", "/usr/local/share/fonts"});
        if (const char* home = std::getenv("HOME")) dirs.push_back(std::filesystem::path(home) / ".local" / "share" / "fonts");
#endif
        m_font_styles.bind_fonts(m_renderer.get(), dirs, font_path);
        for (const char* style : {"Default", "ProductDescText"}) {
            if (ui::Font* f = m_font_styles.font(style)) log::info("Font for {}: {}", style, f->path().string());
        }
    }
    m_font = m_font_styles.shared_font("Default");
    if (!m_font && !font_path.empty()) {
        m_font = ui::Font::load(m_renderer.get(), font_path, error);
        if (m_font) log::info("UI font: {}", font_path.string());
        else log::warn("No UI font ({}); captions will be hidden", error);
    } else if (!m_font) {
        log::warn("No uiFont configured; captions will be hidden");
    }
    if (m_font) font_path = m_font->path();

    // Main menu layout from the game's ui.package.
    constexpr ResourceKey kMainMenu{type_ids::UIScript, 0xA99D8A11, 0x49001017, 0};
    m_main_menu = std::make_unique<ui::View>(m_renderer.get(), m_resources);
    m_main_menu->set_font(m_font.get(), &m_font_styles);
    m_main_menu->set_language(static_cast<uint8_t>(m_config.language));
    m_main_menu->set_sound_handler([this](uint32_t ev) { play_ui_sound(ev); });
    if (m_main_menu->load(kMainMenu, error)) {
        // The menu sits in the middle of its backdrop (a blurred neighborhood, 1044x788),
        // which fills the screen the way the game shows it.
        constexpr ResourceKey kMenuBackdrop{type_ids::Image, 0x499DB772, 0xCCC9AF70, 0};
        std::string backdrop_error;
        if (auto data = m_resources.read(kMenuBackdrop, backdrop_error)) {
            if (auto img = decode_image(*data, backdrop_error)) {
                m_menu_backdrop = m_renderer->create_texture(img->width, img->height, img->rgba.data());
            }
        }
        constexpr ResourceKey kMenuShade{type_ids::Image, 0x499DB772, 0xCCC30121, 0};
        if (auto data = m_resources.read(kMenuShade, backdrop_error)) {
            if (auto img = decode_image(*data, backdrop_error)) {
                m_menu_shade = m_renderer->create_texture(img->width, img->height, img->rgba.data());
            }
        }
        if (m_menu_backdrop) {
            m_renderer->set_logical_size(static_cast<float>(m_menu_backdrop->width()), static_cast<float>(m_menu_backdrop->height()));
            m_menu_x = std::floor((static_cast<float>(m_menu_backdrop->width()) - m_main_menu->width()) / 2);
            m_menu_y = std::floor((static_cast<float>(m_menu_backdrop->height()) - m_main_menu->height()) / 2);
            m_main_menu->set_offset(m_menu_x, m_menu_y);
        } else {
            log::warn("Main menu backdrop unavailable: {}", backdrop_error);
            m_renderer->set_logical_size(m_main_menu->width(), m_main_menu->height());
        }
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
        m_chooser->set_origin(m_menu_x, m_menu_y);
        if (m_chooser->attach(*m_main_menu, std::move(hoods), error)) {
            log::info("Neighborhood chooser: {} of {} neighborhoods shown, {} page(s)", m_chooser->count(), found, m_chooser->page_count());
        } else {
            log::error("Neighborhood chooser unavailable: {}", error);
            m_chooser.reset();
        }
        m_hood_preview = std::make_unique<NeighborhoodPreviewDialog>(m_renderer.get(), m_resources, m_font.get(), &m_font_styles,
            static_cast<uint8_t>(m_config.language));
        m_hood_preview->set_sound_handler([this](uint32_t ev) { play_ui_sound(ev); });
        if (!m_hood_preview->load(error)) {
            log::error("Neighborhood popup unavailable: {}", error);
            m_hood_preview.reset();
        }
    } else {
        log::error("Could not load main menu layout {}: {}", kMainMenu, error);
    }
    m_loading = std::make_unique<LoadingScreen>(m_renderer.get(), m_resources, m_font.get(), static_cast<uint8_t>(m_config.language),
        m_font ? font_path : std::filesystem::path());

    m_hood_view = std::make_unique<NeighborhoodView>(m_resources);
    // While a neighborhood loads, a big lot can take many seconds to build on
    // this thread. Windows calls a window that doesn't take its messages for
    // five seconds "not responding" and freezes its picture, so the messages
    // are taken now and then (the events wait in SDL's queue until the main
    // loop gets to them).
    m_hood_view->set_busy_handler([this] {
        if (m_screen == Screen::Loading) SDL_PumpEvents();
    });
    if (!m_hood_view->init(error)) {
        log::error("Neighborhood view unavailable: {}", error);
        m_hood_view.reset();
    }
    m_live_hud = std::make_unique<LiveHud>(m_renderer.get(), m_resources, m_font.get(), &m_font_styles,
        static_cast<uint8_t>(m_config.language));
    m_live_hud->set_sound_handler([this](uint32_t ev) { play_ui_sound(ev); });
    m_live_hud->set_loop_sound_handlers(
        [this](uint32_t ev) { return m_sound ? m_sound->play_event(ev, AudioMixer::Bus::Ui, 1.0f, 0.0f, true) : 0; },
        [this](int voice) {
            if (m_sound) m_sound->mixer().stop(voice, 0.05f);
        });
    m_live_hud->set_thumbnailer([this](const BuyItem& item, int size, std::vector<uint8_t>& rgba) {
        if (!m_hood_view) return false;
        if (item.kind == BuyItem::Kind::Object || item.kind == BuyItem::Kind::Fence) return m_hood_view->render_thumbnail(item.model, size, rgba);
        if (item.kind == BuyItem::Kind::Roof || item.kind == BuyItem::Kind::TerrainPaint) return m_hood_view->texture_thumbnail(item.material, size, rgba);
        if (item.kind == BuyItem::Kind::Tool) return m_hood_view->material_thumbnail(item.material, item.subsort == "wall", size, rgba);
        return m_hood_view->material_thumbnail(item.material, item.kind == BuyItem::Kind::Wall, size, rgba);
    });
    // Buy mode: a catalog object picked is held over the lot to be placed.
    m_live_hud->set_pick_handler([this](const BuyItem& item) { return m_hood_view && m_hood_view->hold_purchase(item); });
    // The Relationships panel's family tree: the neighbourhood's families.
    m_live_hud->set_family_source([this]() -> const FamilyGraph* { return m_hood_view ? &m_hood_view->family_graph() : nullptr; });
    // Build mode: a tool or covering picked from the catalog is used on the lot.
    m_live_hud->set_build_pick_handler([this](const BuyItem& item) { return m_hood_view && m_hood_view->hold_build_tool(item); });
    if (m_hood_view) {
        // Sounds the game's animations name (doors, taps, footsteps) are
        // sound events keyed by the name's hash.
        m_hood_view->set_sound_player([this](const std::string& name, float volume, float pan) {
            if (m_sound) m_sound->play_named(name, AudioMixer::Bus::Effects, volume, pan);
        });
        // Scripts' sounds (a piano's music) play on until they end or are stopped.
        NeighborhoodView::ScriptSounds sounds;
        sounds.play = [this](const std::string& name, float volume, float pan, bool loop, int level) {
            if (!m_sound) return 0;
            if (const int station = m_sound->play_station(name, volume, pan)) return station;
            return m_sound->play_named(name, AudioMixer::Bus::Effects, volume, pan, loop, level);
        };
        sounds.stop = [this](int voice) {
            if (m_sound) m_sound->stop_voice(voice, 0.3f);
        };
        sounds.playing = [this](int voice) { return m_sound && m_sound->voice_playing(voice); };
        sounds.move = [this](int voice, float volume, float pan) {
            if (m_sound) m_sound->move_voice(voice, volume, pan);
        };
        sounds.play_sound = [this](std::shared_ptr<const PcmSound> sound, double from, float volume, float pan) {
            return m_sound && m_sound->mixer().is_open() ? m_sound->mixer().play(std::move(sound), AudioMixer::Bus::Effects, volume, false, pan, 1.0f, from) : 0;
        };
        m_hood_view->set_script_sounds(std::move(sounds));
        // What the screens show (TV channels, video games).
        m_hood_view->load_broadcasts(m_config.game_data_path / "TSData" / "Res");
    }
    if (!m_live_hud->load(error)) {
        log::error("Live mode panels unavailable: {}", error);
        m_live_hud.reset();
    }
    // The pie menu, in the game's "piemenu" font size, with its button sounds.
    m_pie_view = std::make_unique<PieMenuView>(m_renderer.get(), m_resources, m_font.get(),
        m_font_styles.size("piemenu", pie_constants::kFontSize));
    m_pie_view->set_sound_handler([this](const char* name) { play_ui_sound(instance_hash(name)); });
    m_hood_hud = std::make_unique<NeighborhoodHud>(m_renderer.get(), m_resources, m_font.get(), &m_font_styles,
        static_cast<uint8_t>(m_config.language));
    m_hood_hud->set_sound_handler([this](uint32_t ev) { play_ui_sound(ev); });
    // The Decorations panel's pictures, drawn from the decorations' models.
    m_hood_hud->set_decoration_thumbnailer([this](const DecorationItem& item, int size, std::vector<uint8_t>& rgba) {
        return m_hood_view && m_hood_view->render_thumbnail(item.model, size, rgba);
    });
    if (!m_hood_hud->load(error)) {
        log::error("Neighborhood panels unavailable: {}", error);
        m_hood_hud.reset();
    }
    if (m_hood_view && m_hood_hud) {
        // A click on a lot opens its dialog (Enter Lot is there), as in the game.
        m_hood_view->set_lot_click_handler([this](int32_t lot) { m_hood_hud->lot_clicked(lot); });
        // A new lot from the bin, clicked down: the interface asks its name and type.
        m_hood_view->set_lot_placed_handler([this] { m_hood_hud->lot_placed(); });
    }
    // The Options pages show and change the settings; each change is applied
    // at once and saved to the config file.
    const auto settings_changed = [this] {
        apply_settings();
        std::string save_error;
        if (!m_config.save_settings(m_config_path, save_error)) log::warn("Settings not saved: {}", save_error);
    };
    if (m_live_hud) m_live_hud->set_settings(&m_config, settings_changed);
    if (m_hood_hud) m_hood_hud->set_settings(&m_config, settings_changed);
    apply_settings();
    if (options.open_cas) open_create_a_sim();
    m_launch_family_tree = options.open_family_tree;
    if (!options.lab.empty() && m_hood_view) {
        // "object:Interaction" (the interaction's name may itself hold a
        // colon), or several separated by ';', done one after another.
        NeighborhoodView::LabRequest lab;
        if (options.lab != "*") {
            std::string first = options.lab;
            if (const auto semi = first.find(';'); semi != std::string::npos) {
                std::string rest = first.substr(semi + 1);
                first.resize(semi);
                for (size_t at = 0; at <= rest.size();) {
                    const size_t end = std::min(rest.find(';', at), rest.size());
                    if (end > at) lab.then.push_back(rest.substr(at, end - at));
                    at = end + 1;
                }
            }
            const auto colon = first.find(':');
            lab.object = first.substr(0, colon);
            if (colon != std::string::npos) lab.interaction = first.substr(colon + 1);
        }
        lab.sim = options.lab_sim;
        lab.log_path = options.lab_log;
        lab.cancel = options.lab_cancel;
        m_hood_view->start_lab(std::move(lab));
        if (!options.sweep.empty()) {
            NeighborhoodView::SweepOptions sweep;
            sweep.path = options.sweep;
            sweep.over = options.sweep_catalog ? NeighborhoodView::SweepOver::Catalog
                : options.sweep_socials        ? NeighborhoodView::SweepOver::Socials
                                               : NeighborhoodView::SweepOver::Lot;
            sweep.part = options.sweep_part;
            sweep.parts = options.sweep_parts;
            sweep.from = options.sweep_from;
            sweep.only = options.sweep_only;
            sweep.as = options.sweep_as;
            m_hood_view->start_sweep(std::move(sweep));
        }
        if (!options.lab_shots.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(options.lab_shots, ec);
        }
    }
    if (!options.open_neighborhood.empty()) {
        m_launch_lot = options.open_lot;
        for (const auto& n : m_all_hoods) {
            if (n.info.prefix == options.open_neighborhood) open_neighborhood(n);
        }
    }
    return true;
}

void Application::load_content()
{
    // The base game and every expansion and stuff pack found with it, each
    // indexed as its own layer in release order so later packs override earlier ones.
    std::vector<std::string> warnings;
    m_install = GameInstall::discover(m_config.game_data_path,
        GameInstall::Options{m_config.expansion_paths, m_config.scan_for_expansions}, warnings);
    for (const auto& w : warnings) log::warn("Install: {}", w);
    if (m_install.products().empty()) {
        log::warn("No TSData/Res folder under {}; skipping content index", m_config.game_data_path.string());
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::string> failures;
    for (const auto& product : m_install.products()) {
        const auto before = m_resources.stats().packages;
        m_resources.add_directory(product.res(), failures, static_cast<uint8_t>(product.product));
        log::info("Product {} ({}): {} packages from {}", product_info(product.product).code,
            product_info(product.product).name, m_resources.stats().packages - before, product.root.string());
    }
    load_lighting();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    const auto st = m_resources.stats();
    log::info("Indexed {} packages ({} failed), {} resources, {} unique keys ({} replaced by a later pack) in {} ms",
        st.packages, st.failed_packages, st.resources, st.unique_keys, st.overridden, ms);
}

void Application::apply_settings()
{
    namespace op = options_pages;
    if (m_sound) {
        // Each kind of sound at its slider's level, or silent when muted.
        auto& mixer = m_sound->mixer();
        auto level = [this](float v, const char* mute) { return op::value(m_config, mute) ? 0.0f : v; };
        const float effects = level(m_config.volume.effects, op::kMuteEffects);
        mixer.set_master_volume(m_config.volume.master);
        mixer.set_bus_volume(AudioMixer::Bus::Music, level(m_config.volume.music, op::kMuteMusic));
        mixer.set_bus_volume(AudioMixer::Bus::Effects, effects);
        mixer.set_bus_volume(AudioMixer::Bus::Ui, effects);
        mixer.set_bus_volume(AudioMixer::Bus::Voice, level(m_config.volume.voices, op::kMuteVoices));
        mixer.set_bus_volume(AudioMixer::Bus::Ambience, level(m_config.volume.ambience, op::kMuteAmbience));
        mixer.set_quality(op::audio_quality(m_config));
        // The songs ticked on the Audio page.
        m_sound->set_track_filter([this](uint32_t list, const ResourceKey& track) { return op::track_enabled(m_config, list, track); });
    }
    gfx::set_lighting_quality(op::value(m_config, op::kLighting));
    m_ui_scale = op::ui_scale(m_config);
    if (m_hood_view) {
        m_hood_view->set_edge_scrolling(op::value(m_config, op::kEdgeScrolling) != 0);
        m_hood_view->set_shadows(op::value(m_config, op::kShadows) != 0);
        m_hood_view->set_reflections(op::value(m_config, op::kReflections) != 0);
    }
    if (m_cas) m_cas->set_reflections(op::value(m_config, op::kReflections) != 0);
}

void Application::load_lighting()
{
    // The game's lighting states (day, night, neighbourhood...) from the
    // latest pack that has a lighting file; without one, genie's own light.
    const auto& products = m_install.products();
    for (auto it = products.rbegin(); it != products.rend(); ++it) {
        const std::filesystem::path file = it->res() / "Lights" / "Lighting.txt";
        std::ifstream in(file, std::ios::binary);
        if (!in) continue;
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto states = gfx::parse_lighting_states(text);
        if (states.empty()) continue;
        log::info("Lighting: {} states from {}", states.size(), file.string());
        gfx::set_lighting_states(std::move(states));
        return;
    }
    log::warn("No lighting file (TSData/Res/Lights/Lighting.txt) found; using genie's own light");
}

void Application::to_pixels(float wx, float wy, float& px, float& py) const
{
    int pw = 0, ph = 0, ww = 0, wh = 0;
    m_window.drawable_size(pw, ph);
    SDL_GetWindowSize(m_window.handle(), &ww, &wh);
    px = wx * (ww > 0 ? static_cast<float>(pw) / ww : 1.0f);
    py = wy * (wh > 0 ? static_cast<float>(ph) / wh : 1.0f);
}

void Application::to_ui(float wx, float wy, float& px, float& py) const
{
    to_pixels(wx, wy, px, py);
    px /= m_ui_scale;
    py /= m_ui_scale;
}

bool Application::hud_event(const SDL_Event& ev)
{
    if (!m_live_hud || !m_hood_view || !m_hood_view->in_lot_view() || m_hood_view->pie_menu()) {
        m_hud_captured = false;
        return false;
    }
    float px = 0, py = 0;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
        to_ui(ev.motion.x, ev.motion.y, px, py);
        m_over_live_panel = m_live_hud->mouse_move(px, py);
        return m_hud_captured;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (ev.button.button == SDL_BUTTON_RIGHT) {
            // A right-click on a want or fear holds it (or lets it go).
            to_ui(ev.button.x, ev.button.y, px, py);
            const auto slot = m_live_hud->want_slot_at(px, py);
            if (!slot) return false;
            const bool held = m_hood_view->toggle_want_lock(slot->first, slot->second);
            play_ui_sound(held ? ui::View::kDefaultClickSound : instance_hash("ui_error"));
            return true;
        }
        if (ev.button.button != SDL_BUTTON_LEFT) return false;
        to_ui(ev.button.x, ev.button.y, px, py);
        m_hud_captured = m_live_hud->mouse_down(px, py);
        return m_hud_captured;
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (ev.button.button != SDL_BUTTON_LEFT || !m_hud_captured) return false;
        m_hud_captured = false;
        to_ui(ev.button.x, ev.button.y, px, py);
        std::optional<NeighborhoodView::HudCommand> command;
        int sim = -1;
        m_live_hud->mouse_up(px, py, command, sim);
        if (command) m_hood_view->hud_command(*command, sim);
        live_hud_action();
        return true;
    }
    case SDL_EVENT_KEY_DOWN: {
        // The food dialog, while it's open: Enter is OK, Esc Cancel.
        if (m_live_hud->food_dialog_open()) {
            if (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) m_live_hud->food_dialog()->accept();
            else if (ev.key.key == SDLK_ESCAPE) m_live_hud->food_dialog()->cancel();
            return true;
        }
        if (m_live_hud->question_open()) {
            if (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) m_live_hud->question_dialog().accept();
            else if (ev.key.key == SDLK_ESCAPE) m_live_hud->question_dialog().cancel();
            return true;
        }
        // The control panel's shortcuts: the modes, Story Mode, Options, snapshots.
        std::optional<LiveHud::Key> key;
        switch (ev.key.key) {
        case SDLK_F1: key = LiveHud::Key::F1; break;
        case SDLK_F2: key = LiveHud::Key::F2; break;
        case SDLK_F3: key = LiveHud::Key::F3; break;
        case SDLK_F4: key = LiveHud::Key::F4; break;
        case SDLK_F5: key = LiveHud::Key::F5; break;
        case SDLK_C: key = LiveHud::Key::C; break;
        case SDLK_V: key = LiveHud::Key::V; break;
        default: break;
        }
        if (!key) return false;
        m_live_hud->press(*key);
        live_hud_action();
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        float mx = 0, my = 0;
        SDL_GetMouseState(&mx, &my);
        to_ui(mx, my, px, py);
        return m_live_hud->mouse_move(px, py);
    }
    default:
        return false;
    }
}

bool Application::hood_hud_event(const SDL_Event& ev, bool& running)
{
    if (!m_hood_hud || !m_hood_view || m_hood_view->in_lot_view()) {
        m_hood_hud_captured = false;
        return false;
    }
    float px = 0, py = 0;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
        to_ui(ev.motion.x, ev.motion.y, px, py);
        // Over a panel no lot shows its card; the world still sees the motion (a drag goes on).
        m_over_hood_panel = m_hood_hud->mouse_move(px, py);
        return m_hood_hud_captured || m_hood_hud->modal();
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (ev.button.button != SDL_BUTTON_LEFT) return m_hood_hud->modal();
        to_ui(ev.button.x, ev.button.y, px, py);
        m_hood_hud_captured = m_hood_hud->mouse_down(px, py);
        return m_hood_hud_captured;
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (ev.button.button != SDL_BUTTON_LEFT || !m_hood_hud_captured) return m_hood_hud->modal();
        m_hood_hud_captured = false;
        to_ui(ev.button.x, ev.button.y, px, py);
        NeighborhoodHud::Command command = NeighborhoodHud::Command::None;
        int32_t lot = 0;
        m_hood_hud->mouse_up(px, py, command, lot);
        hood_hud_command(command, lot, running);
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        return m_hood_hud->modal();
    case SDL_EVENT_TEXT_INPUT:
        if (!m_hood_hud->typing()) return false;
        m_hood_hud->text_input(ev.text.text);
        return true;
    case SDL_EVENT_KEY_DOWN:
        // Naming a new lot: the keys are for the name.
        if (m_hood_hud->typing()) {
            NeighborhoodHud::Command command = NeighborhoodHud::Command::None;
            m_hood_hud->typing_key(static_cast<int>(ev.key.key), command);
            hood_hud_command(command, 0, running);
            return true;
        }
        if (ev.key.repeat) return m_hood_hud->modal();
        return m_hood_hud->key_down(static_cast<int>(ev.key.key)) || m_hood_hud->modal();
    default:
        return false;
    }
}

void Application::hood_hud_command(NeighborhoodHud::Command command, int32_t lot, bool& running)
{
    using Command = NeighborhoodHud::Command;
    switch (command) {
    case Command::None: break;
    case Command::ZoomIn: m_hood_view->hud_command(NeighborhoodView::HudCommand::ZoomIn); break;
    case Command::ZoomOut: m_hood_view->hud_command(NeighborhoodView::HudCommand::ZoomOut); break;
    case Command::RotateLeft: m_hood_view->hud_command(NeighborhoodView::HudCommand::RotateLeft); break;
    case Command::RotateRight: m_hood_view->hud_command(NeighborhoodView::HudCommand::RotateRight); break;
    case Command::EnterLot:
    case Command::MoveIn:
        // A family moved in from the bin this session arrives by the mailbox
        // (the first time it opens; they stay on the lot for the rest of the session).
        if (const auto residents = m_hood_hud->moved_in_sims(lot); !residents.empty()) m_hood_view->move_in_family(lot, residents);
        else if (command == Command::MoveIn) log::info("The family moving into lot {} has no Sims to bring", lot);
        // As in the game, the lot opens once the family has moved in.
        if (!m_hood_view->open_lot(lot)) log::warn("Lot {} isn't in this neighborhood", lot);
        break;
    case Command::CreateLot: {
        // The lot clicked down and named: it joins the neighborhood.
        const auto [a, b] = m_hood_hud->placing_lot();
        LotSummary made;
        made.name = m_hood_hud->new_lot_name();
        made.type = m_hood_hud->new_lot_community() ? 1 : 0;
        made.width = static_cast<uint32_t>(a);
        made.depth = static_cast<uint32_t>(b);
        made.id = m_hood_view->create_lot(made.name, made.community());
        if (made.id) m_hood_hud->add_lot(made);
        else log::warn("The new lot \"{}\" couldn't be made", made.name);
        break;
    }
    case Command::CreateFamily: open_create_a_sim(); break;
    case Command::MainMenu:
        m_screen = Screen::MainMenu;
        SDL_SetWindowTitle(m_window.handle(), "Genie");
        break;
    case Command::Quit: running = false; break;
    }
}

void Application::open_create_a_sim()
{
    if (!m_cas) {
        m_cas = std::make_unique<CreateASim>(m_renderer.get(), m_resources, m_font.get(), &m_font_styles,
            static_cast<uint8_t>(m_config.language));
        m_cas->set_sound_handler([this](uint32_t ev) { play_ui_sound(ev); });
        std::string error;
        if (!m_cas->load(error)) {
            log::error("Create a Sim unavailable: {}", error);
            m_cas.reset();
            return;
        }
    }
    m_cas_return = m_screen == Screen::CreateASim ? Screen::MainMenu : m_screen;
    m_cas->set_reflections(options_pages::value(m_config, options_pages::kReflections) != 0);
    m_cas->begin();
    m_screen = Screen::CreateASim;
    SDL_StartTextInput(m_window.handle());
    SDL_SetWindowTitle(m_window.handle(), "Genie - Create a Sim");
}

void Application::close_create_a_sim()
{
    SDL_StopTextInput(m_window.handle());
    m_screen = m_cas_return;
    SDL_SetWindowTitle(m_window.handle(), m_screen == Screen::Neighborhood && m_hood_view ? ("Genie - " + m_hood_view->name()).c_str() : "Genie");
}

bool Application::cas_event(const SDL_Event& ev)
{
    if (!m_cas) return false;
    float px = 0, py = 0;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
        to_pixels(ev.motion.x, ev.motion.y, px, py);
        m_cas->mouse_move(px, py);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        to_pixels(ev.button.x, ev.button.y, px, py);
        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) m_cas->mouse_down(px, py, ev.button.button != SDL_BUTTON_LEFT);
        else m_cas->mouse_up(px, py, ev.button.button != SDL_BUTTON_LEFT);
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        m_cas->mouse_wheel(ev.wheel.y);
        return true;
    case SDL_EVENT_TEXT_INPUT:
        m_cas->text_input(ev.text.text);
        return true;
    case SDL_EVENT_KEY_DOWN:
        // Esc leaves Create a Sim unless it ends typing a name.
        if (ev.key.key == SDLK_ESCAPE && !m_cas->typing()) {
            close_create_a_sim();
            return true;
        }
        m_cas->key_down(static_cast<int>(ev.key.key), (ev.key.mod & SDL_KMOD_CTRL) != 0);
        return true;
    default:
        return false;
    }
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
    // The loading screen first; the neighborhood is built behind it (loading_step).
    // (`hood` may be the popup's own, so it's copied before the popup closes.)
    m_loading_hood = hood;
    m_loading_stage = 0;
    show_hood_preview(nullptr);
    m_screen = Screen::Loading;
    if (m_loading) {
        m_loading->start(*m_loading_hood);
        // The loading screen draws itself on its own thread, so it stays smooth
        // while the neighborhood is built here.
        int pw = 0, ph = 0;
        m_window.drawable_size(pw, ph);
        m_loading->start_thread(m_window.handle(), pw, ph);
    }
}

void Application::loading_step()
{
    if (!m_loading_hood || !m_hood_view) {
        m_screen = Screen::MainMenu;
        return;
    }
    const Neighborhood& hood = *m_loading_hood;
    switch (m_loading_stage) {
    case 0: // the loading screen has been shown once; now the heavy work
        m_loading_stage = 1;
        break;
    case 1: {
        const auto started = std::chrono::steady_clock::now();
        std::string error;
        if (!m_hood_view->open(hood, error)) {
            log::error("Could not open {}: {}", hood.info.prefix, error);
            if (m_loading) m_loading->stop_thread();
            m_loading_hood.reset();
            m_screen = Screen::MainMenu;
            return;
        }
        if (m_hood_hud) {
            // Albums are kept in UserData/Storytelling, beside Neighborhoods.
            const auto storytelling = hood.folder().parent_path().parent_path() / "Storytelling";
            m_hood_hud->set_neighborhood(hood, storytelling, m_hoods_visited.insert(hood.info.prefix).second);
        }
        log::info("Loading {}: neighborhood opened in {} ms", hood.info.prefix,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
        m_loading_stage = 2;
        break;
    }
    case 2: {
        // Every lot drawn in full, a few each frame so the loading screen keeps moving.
        const auto started = std::chrono::steady_clock::now();
        // (With the loading screen on its own thread, only the window's events need a look-in now and then.)
        const auto budget = std::chrono::milliseconds(m_loading && m_loading->threaded() ? 250 : 40);
        bool more = true;
        while (more && std::chrono::steady_clock::now() - started < budget) more = m_hood_view->load_next_lot_preview();
        if (!more) m_loading_stage = 3;
        break;
    }
    default: {
        // One frame of the neighborhood drawn behind the loading screen, so its
        // models and textures are on the graphics card before it's shown.
        // The loading screen's thread stops first: the window is the main thread's again.
        if (m_loading) m_loading->stop_thread();
        int pw = 0, ph = 0;
        m_window.drawable_size(pw, ph);
        m_hood_view->update(0);
        m_hood_view->draw(pw, ph);
        log::info("Loading {}: done", hood.info.prefix);
        m_loading_hood.reset();
        m_screen = Screen::Neighborhood;
        SDL_SetWindowTitle(m_window.handle(), ("Genie - " + hood.info.prefix).c_str());
        if (m_launch_lot != 0) {
            if (!m_hood_view->open_lot(m_launch_lot)) log::warn("Lot {} isn't in this neighborhood", m_launch_lot);
            m_launch_lot = 0;
        }
        break;
    }
    }
    if (m_loading) m_loading->set_progress(m_loading_stage <= 1 ? 0.05f : 0.1f + 0.9f * m_hood_view->lot_previews_loaded());
}

void Application::show_hood_preview(const Neighborhood* hood)
{
    if (!m_hood_preview) {
        if (hood) open_neighborhood(*hood); // no popup: straight in
        return;
    }
    if (hood) m_hood_preview->open(*hood);
    else m_hood_preview->close();
}

void Application::play_ui_sound(uint32_t event)
{
    if (m_sound) m_sound->play_event(event, AudioMixer::Bus::Ui);
}

void Application::update_cursor(double dt)
{
    CursorKind kind = CursorKind::Arrow;
    if (m_screen == Screen::Loading) {
        kind = CursorKind::Busy;
    } else if (m_screen == Screen::Neighborhood && m_hood_view) {
        float mx = 0, my = 0;
        int ww = 0, wh = 0;
        SDL_GetMouseState(&mx, &my);
        SDL_GetWindowSize(m_window.handle(), &ww, &wh);
        const bool lot = m_hood_view->in_lot_view();
        const bool over_panel = lot ? m_live_hud && (m_hud_captured || m_over_live_panel)
                                    : m_hood_hud && (m_hood_hud_captured || m_over_hood_panel || m_hood_hud->modal());
        if (ww > 0 && wh > 0) kind = m_hood_view->cursor_kind(mx / static_cast<float>(ww), my / static_cast<float>(wh), over_panel);
        // Carrying a family from the Families bin out over the neighborhood:
        // the game's move-in sparkle (the edge-scroll arrows still win).
        if (!lot && kind == CursorKind::Arrow && m_hood_hud && m_hood_hud->moving_in() && !over_panel) kind = CursorKind::MoveIn;
    }
    m_cursors.show(kind, dt);
}

void Application::update_music()
{
    if (!m_sound) return;
    SoundSystem::Music want = SoundSystem::Music::MainMenu;
    if (m_screen == Screen::Neighborhood && m_hood_view)
        // Live mode has no score: the game plays music there only from stereos and radios.
        want = !m_hood_view->in_lot_view() ? SoundSystem::Music::Neighborhood
            : m_live_hud && m_live_hud->buy_mode() ? SoundSystem::Music::Buy   // Buy and Build mode have their own music
            : m_live_hud && m_live_hud->build_mode() ? SoundSystem::Music::Build
            : SoundSystem::Music::None;
    m_sound->set_music(want);
    // The ambience: what the camera hears in the neighborhood or on a lot (none in the menus or Create a Sim).
    m_sound->set_ambience(m_screen == Screen::Neighborhood && m_hood_view ? m_hood_view->ambience_scene() : AmbienceScene{});
    m_sound->update();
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
    if (m_screen == Screen::CreateASim && m_cas) {
        m_cas->draw(pw, ph);
        return;
    }
    if (m_screen == Screen::Neighborhood && m_hood_view) {
        const Uint64 scene_start = SDL_GetTicksNS();
        // This frame's timer queries; the oldest frame's are read first.
        read_gpu_timers();
        if (!m_gpu_timers[0][0]) gl::GenQueries(kGpuTimerFrames * 2, &m_gpu_timers[0][0]);
        const unsigned* timers = m_gpu_timers[m_gpu_timer_frame];
        m_gpu_timer_used[m_gpu_timer_frame] = true;
        m_gpu_timer_frame = (m_gpu_timer_frame + 1) % kGpuTimerFrames;
        // A plumbob floats over every lot a family lives on.
        if (m_hood_hud && !m_hood_view->in_lot_view()) m_hood_view->set_family_lots(m_hood_hud->family_lots());
        // An empty lot carried from the bin follows the mouse out over the
        // neighborhood (not over the panels); typing its name takes the keys.
        if (m_hood_hud && !m_hood_view->in_lot_view()) {
            auto [a, b] = m_hood_hud->placing_lot();
            if (m_over_hood_panel) a = b = 0;
            m_hood_view->set_lot_placement(a, b);
            if (!m_hood_hud->naming_lot() && m_hood_view->lot_held()) m_hood_view->cancel_lot_placement();
            // The Decorations panel's tools work out over the neighborhood
            // (not over the panels), while the panel is open.
            for (const auto& r : m_hood_hud->take_decoration_requests()) {
                if (r.kind == NeighborhoodHud::DecorationRequest::Undo) m_hood_view->undo_decoration();
                else if (r.kind == NeighborhoodHud::DecorationRequest::Redo) m_hood_view->redo_decoration();
                else m_hood_view->set_decoration_tool(r.tool, r.guid);
            }
            if (!m_hood_hud->decorating() && m_hood_view->decoration_tool() != DecorationTool::None) m_hood_view->set_decoration_tool(DecorationTool::None);
            m_hood_view->set_decoration_hidden(m_over_hood_panel);
            m_hood_hud->set_decoration_state(m_hood_view->decoration_tool(), m_hood_view->decoration_held(), m_hood_view->can_undo_decoration(),
                m_hood_view->can_redo_decoration());
            if (m_hood_hud->typing() != SDL_TextInputActive(m_window.handle())) {
                if (m_hood_hud->typing()) SDL_StartTextInput(m_window.handle());
                else SDL_StopTextInput(m_window.handle());
            }
        }
        gl::BeginQuery(gl::TIME_ELAPSED, timers[0]);
        m_hood_view->draw(pw, ph);
        gl::EndQuery(gl::TIME_ELAPSED);
        const Uint64 hud_start = SDL_GetTicksNS();
        m_times.scene_ns += hud_start - scene_start;
        gl::BeginQuery(gl::TIME_ELAPSED, timers[1]);
        // Over the 3D view, 2D draws in window pixels (the menus' layout size
        // would letterbox it), divided by the UI scale: the panels lay out in
        // that size (uw by uh) and the renderer stretches it over the window.
        const float layout_w = m_renderer->logical_width(), layout_h = m_renderer->logical_height();
        const int uw = std::max(1, static_cast<int>(std::lround(pw / m_ui_scale)));
        const int uh = std::max(1, static_cast<int>(std::lround(ph / m_ui_scale)));
        m_renderer->set_logical_size(static_cast<float>(uw), static_cast<float>(uh));
        m_renderer->begin(pw, ph);
        m_renderer->set_ui_scale(m_ui_scale);
        // Label for the open lot (the neighborhood's panels show the lot under the cursor).
        const bool panels = m_hood_hud && !m_hood_view->in_lot_view();
        const std::string label = panels ? std::string() : m_hood_view->status_text();
        if (!label.empty() && m_font) {
            m_renderer->begin(uw, uh);
            const float size = 16.0f;
            const float w = m_font->measure(label, size);
            m_renderer->fill_rect({8, 8, w + 16, m_font->line_height(size) + 8}, {0, 0, 0, 160});
            m_font->draw(label, 16, 12, size, {255, 255, 255, 255});
            m_renderer->flush();
        }
        if (m_live_hud && m_hood_view->in_lot_view()) {
            // Buy mode follows the panel: time stops and objects can be placed.
            m_hood_view->set_buy_mode(m_live_hud->buy_mode());
            // Build mode likewise: time stops and the tools work on the lot.
            m_hood_view->set_build_mode(m_live_hud->build_mode());
            if (!m_hood_view->holding_purchase() && !m_hood_view->holding_build_tool()) m_live_hud->clear_catalog_pick();
            else if (m_hood_view->holding_build_tool() && !m_live_hud->has_catalog_pick()) m_hood_view->drop_build_tool();
            // --family-tree: pick a resident first, so the tree has a Sim to centre on.
            if (m_launch_family_tree) m_hood_view->pick_first_sim_if_none();
            m_live_hud->update(m_hood_view->hud_info());
            for (const auto& notice : m_hood_view->take_notices()) m_live_hud->notice(notice);
            if (m_launch_family_tree && m_live_hud->open_family_tree()) m_launch_family_tree = false;
            // A shop's food dialog, while a Sim is at one.
            if (FoodDialog* food = m_live_hud->food_dialog()) {
                m_hood_view->asks_for_food(true);
                if (const auto answer = food->take_answer()) m_hood_view->answer_food(*answer);
                const auto request = m_hood_view->food_request();
                if (request && !food->is_open()) food->open(FoodOrder::opening(request->have, request->unit_cost, request->delivery, request->room));
                else if (!request && food->is_open()) food->close();
            }
            // Anything else a script asks.
            QuestionDialog& ask = m_live_hud->question_dialog();
            if (const auto answer = ask.take_answer()) m_hood_view->answer_question(*answer);
            const auto question = m_hood_view->question();
            if (question && !ask.is_open()) ask.open(*question);
            else if (!question && ask.is_open()) ask.close();
            m_live_hud->draw(uw, uh);
        }
        if (panels) {
            m_hood_hud->set_hovered_lot(m_over_hood_panel ? 0 : m_hood_view->hovered_lot_id());
            m_hood_hud->draw(uw, uh);
        }
        draw_pie_menu(uw, uh);
        m_renderer->set_ui_scale(1);
        const Uint64 lab_start = SDL_GetTicksNS();
        m_times.hud_ns += lab_start - hud_start;
        // The animation lab's marks sit on the 3D view: in window pixels.
        m_renderer->set_logical_size(static_cast<float>(pw), static_cast<float>(ph));
        draw_lab_overlay(pw, ph);
        m_renderer->set_logical_size(layout_w, layout_h);
        gl::EndQuery(gl::TIME_ELAPSED);
        m_times.lab_ns += SDL_GetTicksNS() - lab_start;
        return;
    }
    gl::Viewport(0, 0, pw, ph);
    // Outside the menu's backdrop, the game's deep blue.
    gl::ClearColor(0.0f, 33.0f / 255, 61.0f / 255, 1);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    if (m_screen == Screen::Loading && m_loading) {
        const float layout_w = m_renderer->logical_width(), layout_h = m_renderer->logical_height();
        m_renderer->set_logical_size(static_cast<float>(pw), static_cast<float>(ph));
        m_loading->draw(pw, ph);
        m_renderer->set_logical_size(layout_w, layout_h);
        return;
    }
    m_renderer->begin(pw, ph);
    if (m_menu_backdrop) {
        m_renderer->draw(*m_menu_backdrop, nullptr,
            {0, 0, static_cast<float>(m_menu_backdrop->width()), static_cast<float>(m_menu_backdrop->height())});
    }
    if (m_main_menu && m_main_menu->loaded()) {
        m_main_menu->draw_at(m_menu_x, m_menu_y);
        if (m_chooser) m_chooser->draw();
        if (m_hood_preview && m_hood_preview->is_open()) {
            // The menu's shade (its element 0x100A) darkens the menu and its tiles behind the popup.
            if (m_menu_shade) m_renderer->draw(*m_menu_shade, nullptr, {m_menu_x - 70, m_menu_y - 75, 839, 697});
            m_hood_preview->draw(m_menu_x, m_menu_y);
        }
    }
    m_renderer->flush();
}

void Application::draw_lab_overlay(int pw, int ph)
{
    if (!m_hood_view || !m_hood_view->in_lot_view()) return;
    const NeighborhoodView::LabOverlay lab = m_hood_view->lab_overlay(pw, ph);
    if (lab.text.empty() && lab.marks.empty()) return;
    m_renderer->begin(pw, ph);
    auto color = [](const std::array<uint8_t, 4>& c) { return gfx::Color{c[0], c[1], c[2], c[3]}; };
    // Lines as runs of small squares (dotted: spaced out).
    for (const auto& l : lab.lines) {
        const float dx = l.x1 - l.x0, dy = l.y1 - l.y0;
        const float length = std::hypot(dx, dy);
        const float step = l.dotted ? 6.0f : 1.5f;
        const int n = std::min(2000, static_cast<int>(length / step) + 1);
        for (int k = 0; k <= n; ++k) {
            const float t = n > 0 ? static_cast<float>(k) / static_cast<float>(n) : 0;
            m_renderer->fill_rect({l.x0 + dx * t - 1, l.y0 + dy * t - 1, 2, 2}, color(l.color));
        }
    }
    const float size = 13.0f;
    for (const auto& m : lab.marks) {
        // A dark edge so each shows on any floor.
        m_renderer->fill_rect({m.x - m.size / 2 - 1, m.y - m.size / 2 - 1, m.size + 2, m.size + 2}, {0, 0, 0, 200});
        m_renderer->fill_rect({m.x - m.size / 2, m.y - m.size / 2, m.size, m.size}, color(m.color));
        if (!m.label.empty() && m_font) {
            m_font->draw(m.label, m.x + m.size / 2 + 3 + 1, m.y - size / 2 + 1, size, {0, 0, 0, 255});
            m_font->draw(m.label, m.x + m.size / 2 + 3, m.y - size / 2, size, {m.color[0], m.color[1], m.color[2], m.color[3]});
        }
    }
    if (m_font && !lab.text.empty()) {
        const float line = m_font->line_height(size);
        float width = 0;
        for (const std::string& t : lab.text) width = std::max(width, m_font->measure(t, size));
        const float x = 8, y = 44;
        m_renderer->fill_rect({x, y, width + 16, line * static_cast<float>(lab.text.size()) + 12}, {0, 0, 0, 170});
        for (size_t i = 0; i < lab.text.size(); ++i) {
            m_font->draw(lab.text[i], x + 8, y + 6 + line * static_cast<float>(i), size, {235, 235, 235, 255});
        }
    }
    m_renderer->flush();
}

void Application::draw_pie_menu(int pw, int ph)
{
    if (!m_hood_view) return;
    const NeighborhoodView::PieMenu* pie = m_hood_view->pie_menu();
    if (m_pie_view) {
        if (pie && !m_pie_view->is_open()) {
            m_pie_view->open(pie->x * static_cast<float>(pw), pie->y * static_cast<float>(ph), pie->items, pie->rejected);
            // A menu with nothing to show closes straight away.
            if (!m_pie_view->is_open()) m_hood_view->choose_pie_item(-1);
        } else if (!pie && m_pie_view->is_open()) {
            m_pie_view->close();
        }
    }
    const bool open = pie && m_pie_view && m_pie_view->is_open();
    // Every frame, so the head's model is let go once the menu closes. It
    // draws in the window's pixels; the menu (pw by ph) is in UI units.
    const float s = m_ui_scale;
    int ww = 0, wh = 0;
    m_window.drawable_size(ww, wh);
    m_hood_view->draw_pie_head(ww, wh, open ? m_pie_view->center_x() * s : 0, open ? m_pie_view->center_y() * s : 0,
        open ? m_pie_view->head_half() * s : 0, open ? m_pie_view->mouse_x() * s : 0, open ? m_pie_view->mouse_y() * s : 0);
    if (open) m_pie_view->draw(pw, ph);
}

bool Application::pie_event(const SDL_Event& ev)
{
    if (!m_pie_view || !m_pie_view->is_open() || !m_hood_view || !m_hood_view->pie_menu()) return false;
    float px = 0, py = 0;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
        to_ui(ev.motion.x, ev.motion.y, px, py);
        m_pie_view->mouse_move(px, py);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        to_ui(ev.button.x, ev.button.y, px, py);
        int entry = -1;
        const PieMenuView::Result r = ev.button.button == SDL_BUTTON_LEFT ? m_pie_view->click(px, py, entry)
            : ev.button.button == SDL_BUTTON_RIGHT                         ? m_pie_view->back()
                                                                           : PieMenuView::Result::None;
        if (r == PieMenuView::Result::Chose) m_hood_view->choose_pie_item(entry);
        if (r == PieMenuView::Result::Closed) m_hood_view->choose_pie_item(-1);
        return true;
    }
    default:
        return false;
    }
}

void Application::live_hud_action()
{
    switch (m_live_hud->take_action()) {
    case LiveHud::Action::LeaveLot:
        // Back to the neighborhood, as Esc does.
        while (m_hood_view->in_lot_view() && m_hood_view->on_escape()) {
        }
        break;
    case LiveHud::Action::MainMenu:
        while (m_hood_view->in_lot_view() && m_hood_view->on_escape()) {
        }
        m_screen = Screen::MainMenu;
        SDL_SetWindowTitle(m_window.handle(), "Genie");
        break;
    case LiveHud::Action::Snapshot:
        // Taken after the next frame is drawn.
        m_snapshot_pending = true;
        break;
    case LiveHud::Action::Undo: m_hood_view->build_undo(); break;
    case LiveHud::Action::Redo: m_hood_view->build_redo(); break;
    case LiveHud::Action::None: break;
    }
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
            if (m_screen == Screen::CreateASim && cas_event(ev)) continue;
            // While a neighborhood loads, only closing the window counts.
            if (m_screen == Screen::Loading && ev.type != SDL_EVENT_QUIT && ev.type != SDL_EVENT_WINDOW_RESIZED
                && ev.type != SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) continue;
            if (m_screen == Screen::Neighborhood && m_hood_view) {
                if (pie_event(ev)) continue;
                if (hud_event(ev)) continue;
                if (hood_hud_event(ev, running)) continue;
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
                    } else if (m_hood_preview && m_hood_preview->is_open()) {
                        show_hood_preview(nullptr);
                    } else {
                        running = false;
                    }
                }
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                m_window.on_resized(ev.window.data1, ev.window.data2);
                // The loading screen's thread lays itself out again at the new size.
                if (m_screen == Screen::Loading && m_loading) {
                    int pw = 0, ph = 0;
                    m_window.drawable_size(pw, ph);
                    m_loading->set_size(pw, ph);
                }
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                if (m_screen == Screen::Loading && m_loading) m_loading->set_size(ev.window.data1, ev.window.data2);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                to_layout(ev.motion.x, ev.motion.y, lx, ly);
                // The neighborhood popup takes the mouse while it's open.
                if (m_hood_preview && m_hood_preview->is_open()) {
                    m_hood_preview->on_mouse_move(lx, ly);
                    break;
                }
                if (m_main_menu) m_main_menu->on_mouse_move(lx, ly);
                if (m_chooser) m_chooser->on_mouse_move(lx, ly);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                to_layout(ev.button.x, ev.button.y, lx, ly);
                if (m_hood_preview && m_hood_preview->is_open()) {
                    if (ev.button.button == SDL_BUTTON_LEFT) m_hood_preview->on_mouse_down(lx, ly);
                    break;
                }
                if (ev.button.button == SDL_BUTTON_LEFT && m_main_menu) {
                    if (auto id = m_main_menu->on_mouse_down(lx, ly)) on_menu_button(*id);
                    if (m_chooser) m_chooser->on_mouse_down(lx, ly);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                to_layout(ev.button.x, ev.button.y, lx, ly);
                if (m_hood_preview && m_hood_preview->is_open()) {
                    if (ev.button.button != SDL_BUTTON_LEFT) break;
                    switch (m_hood_preview->on_mouse_up(lx, ly)) {
                    case NeighborhoodPreviewDialog::Result::Play: open_neighborhood(*m_hood_preview->neighborhood()); break;
                    case NeighborhoodPreviewDialog::Result::Close: show_hood_preview(nullptr); break;
                    default: break;
                    }
                    break;
                }
                if (ev.button.button == SDL_BUTTON_LEFT && m_main_menu) {
                    if (auto id = m_main_menu->on_mouse_up(lx, ly)) on_menu_button(*id);
                    if (m_chooser) {
                        if (const Neighborhood* n = m_chooser->on_mouse_up(lx, ly)) {
                            log::info("Neighborhood {} selected ({})", n->info.prefix, n->package_path.string());
                            show_hood_preview(n);
                        }
                    }
                }
                break;
            default:
                break;
            }
        }

        const Uint64 now = SDL_GetTicksNS();
        double dt = static_cast<double>(now - last_tick) / 1e9;
        // A lab run to a set number of frames steps time evenly, so two runs line up frame for frame.
        if (!options.lab.empty() && options.max_frames > 0) dt = 1.0 / 30.0;
        last_tick = now;
        report_frame_times(now);
        if (m_screen == Screen::Neighborhood && m_hood_view) m_hood_view->update(dt);
        if (m_screen == Screen::MainMenu) {
            if (m_chooser) m_chooser->update(dt);
            if (m_hood_preview && m_hood_preview->is_open()) m_hood_preview->update(dt);
        }
        if (m_screen == Screen::Loading && m_loading) m_loading->update(dt);
        if (m_screen == Screen::CreateASim && m_cas) {
            m_cas->update(dt);
            switch (m_cas->take_result()) {
            case CreateASim::Result::Cancelled:
            case CreateASim::Result::Accepted:
                // The new family goes to the Families bin of the neighborhood it was made for.
                if (m_cas_return == Screen::Neighborhood && m_hood_hud) m_hood_hud->add_created_family(m_cas->created_family());
                close_create_a_sim();
                break;
            default: break;
            }
        }
        update_music();
        update_cursor(dt);
        const Uint64 updated = SDL_GetTicksNS();

        // A minimized window shows nothing: skip drawing and check back a few times a second.
        const bool minimized = (SDL_GetWindowFlags(m_window.handle()) & SDL_WINDOW_MINIMIZED) != 0;
        // While the loading screen draws on its own thread, the main thread leaves the window to it.
        const bool loading_thread = m_screen == Screen::Loading && m_loading && m_loading->threaded();
        // A sweep draws the lot only now and then (it is about the scripts),
        // unless it is filmed; --draw-every does so for any run.
        const int draw_every = options.draw_every > 0 ? options.draw_every : !options.sweep.empty() && options.lab_shots.empty() ? 60 : 1;
        const bool sweep_quiet = draw_every > 1 && m_screen == Screen::Neighborhood && (frame + 1) % draw_every != 0; // the frame a shot takes
        if (!minimized && !loading_thread && !sweep_quiet) render();
        const Uint64 rendered = SDL_GetTicksNS();

        // Frames spent loading don't count toward --frames, so a smoke test sees the neighborhood.
        const bool loading = m_screen == Screen::Loading;
        if (!loading) ++frame;
        const bool last = !loading && options.max_frames > 0 && frame >= options.max_frames;
        if (last && !options.screenshot_path.empty()) {
            save_screenshot(options.screenshot_path);
        }
        if (!options.lab_shots.empty() && !loading && m_screen == Screen::Neighborhood && m_hood_view && m_hood_view->in_lot_view() &&
            frame % options.lab_every == 0) {
            save_screenshot(options.lab_shots / std::format("frame_{:05}.bmp", frame));
        }
        if (m_snapshot_pending && !loading) {
            // The puck's camera: the frame as drawn, into the Snapshots folder.
            m_snapshot_pending = false;
            std::error_code ec;
            const std::filesystem::path folder = std::filesystem::current_path(ec) / "Snapshots";
            std::filesystem::create_directories(folder, ec);
            const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
            save_screenshot(folder / std::format("Snapshot {:%Y-%m-%d %H%M%S}.bmp", now));
        }
        if (!minimized && !loading_thread) m_window.swap();
        // The next piece of loading, once this frame of the loading screen is up.
        if (loading) loading_step();
        const Uint64 swapped = SDL_GetTicksNS();
        if (last || (!options.sweep.empty() && m_hood_view && m_hood_view->sweep_done())) {
            running = false;
        }

        // Hold the frame rate to maxFps: the time left is given back to the
        // system instead of drawing frames nobody sees.
        const int max_fps = minimized ? 10 : m_config.window.max_fps;
        if (max_fps > 0 && running && options.max_frames <= 0) {
            const Uint64 frame_ns = 1'000'000'000ull / static_cast<Uint64>(max_fps);
            const Uint64 spent = swapped - now;
            if (spent < frame_ns) SDL_DelayPrecise(frame_ns - spent);
        }
        m_times.frames += 1;
        m_times.update_ns += updated - now;
        m_times.render_ns += rendered - updated;
        m_times.swap_ns += swapped - rendered;
        m_times.idle_ns += SDL_GetTicksNS() - swapped;
    }
    log::info("Main loop exited after {} frames", frame);
}

void Application::read_gpu_timers()
{
    // The queries of the frame about to be reused: done by now unless the
    // card is several frames behind, and then left unread rather than waited for.
    const int k = m_gpu_timer_frame;
    if (!m_gpu_timer_used[k]) return;
    m_gpu_timer_used[k] = false;
    GLint ready[2] = {0, 0};
    for (int i = 0; i < 2; ++i) gl::GetQueryObjectiv(m_gpu_timers[k][i], gl::QUERY_RESULT_AVAILABLE, &ready[i]);
    if (!ready[0] || !ready[1]) return;
    uint64_t ns[2] = {0, 0};
    for (int i = 0; i < 2; ++i) gl::GetQueryObjectui64v(m_gpu_timers[k][i], gl::QUERY_RESULT, &ns[i]);
    m_times.gpu_scene_ns += ns[0];
    m_times.gpu_2d_ns += ns[1];
    m_times.gpu_frames += 1;
}

void Application::report_frame_times(uint64_t now_ns)
{
    constexpr uint64_t kEvery = 10'000'000'000ull; // ten seconds
    if (m_times.since_ns == 0) m_times.since_ns = now_ns;
    if (now_ns - m_times.since_ns < kEvery || m_times.frames == 0) return;
    const double n = m_times.frames;
    auto ms = [n](uint64_t ns) { return static_cast<double>(ns) / 1e6 / n; };
    const double seconds = static_cast<double>(now_ns - m_times.since_ns) / 1e9;
    std::string models;
    if (m_hood_view) {
        const gfx::ModelRenderer::Stats s = m_hood_view->take_render_stats();
        models = std::format(" ({:.0f} draw calls, {:.0f} of {:.0f} models off screen and skipped)", s.draws / n, s.culled / n, s.instances / n);
    }
    // The scene, the panels and the lab's marks are parts of drawing; the
    // swap includes waiting for the GPU and the display. The graphics card's
    // own times show work the CPU only queued (its waits land wherever the
    // driver makes the CPU catch up).
    std::string gpu;
    if (m_times.gpu_frames > 0) {
        const double g = m_times.gpu_frames;
        gpu = std::format("; graphics card: 3D scene {:.2f} ms, 2D {:.2f} ms", static_cast<double>(m_times.gpu_scene_ns) / 1e6 / g,
            static_cast<double>(m_times.gpu_2d_ns) / 1e6 / g);
    }
    log::info("Frame times: {:.0f} fps; per frame: update {:.2f} ms, drawing {:.2f} ms (3D scene {:.2f} ms{}, panels {:.2f} ms, lab marks {:.2f} ms), swap {:.2f} ms, idle {:.2f} ms{}",
        n / seconds, ms(m_times.update_ns), ms(m_times.render_ns), ms(m_times.scene_ns), models, ms(m_times.hud_ns), ms(m_times.lab_ns),
        ms(m_times.swap_ns), ms(m_times.idle_ns), gpu);
    m_times = {};
    m_times.since_ns = now_ns;
}

void Application::shutdown()
{
    options_pages::set_music(nullptr, {});
    m_sound.reset();
    if (m_loading) m_loading->stop_thread(); // before the window and its context go
    m_hood_view.reset();
    m_chooser.reset();
    m_main_menu.reset();
    m_font.reset();
    m_font_styles.release_fonts();
    m_renderer.reset();
    m_cursors.release();
    m_window.destroy();
    if (m_sdl_initialized) {
        SDL_Quit();
        m_sdl_initialized = false;
    }
    log::info("Genie shut down");
    log::close_file();
}

} // namespace genie
