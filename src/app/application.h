#pragma once

#include "content/game_install.h"
#include "content/resource_index.h"
#include "core/config.h"
#include "gfx/renderer2d.h"
#include "platform/window.h"
#include "ui/ui_view.h"
#include "app/neighborhood_chooser.h"
#include "app/live_hud.h"
#include "app/create_a_sim.h"
#include "app/neighborhood_hud.h"
#include "app/menu_screens.h"
#include "app/neighborhood_view.h"
#include "app/pie_menu.h"
#include "app/sound_system.h"

#include <memory>
#include <optional>
#include <set>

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
    // Open Create a Sim straight away (--cas).
    bool open_cas = false;
    // With --hood, open this lot once the neighborhood is loaded (--lot 82).
    int32_t open_lot = 0;
    // Once a lot is open, show the picked Sim's family tree (--family-tree).
    bool open_family_tree = false;
    // The animation lab, with --hood and --lot: a Sim does an object's
    // interaction ("chairDining:Sit", --lab), with the animation overlay on.
    // --lab-sim picks the Sim (by its place in the lot's list), --lab-log
    // writes what the lab records (JSON lines), --lab-shots saves a picture
    // every --lab-every frames into a folder. --lab-cancel cancels the Sim's
    // interaction from its queue as an animation whose name has the text
    // given starts ("loopsip"), or that many seconds after ("loopsip+1.5").
    // With --frames, time steps a
    // fixed 1/30 s a frame, so runs can be compared.
    std::string lab;
    int lab_sim = -1;
    std::filesystem::path lab_log;
    std::filesystem::path lab_shots;
    int lab_every = 15;
    std::string lab_cancel; // --lab-cancel: when to cancel the lab's interaction
    // --sweep: every interaction on the lot (--hood, --lot) in turn, what
    // each needed that genie can't do yet written here; exits when done.
    std::filesystem::path sweep;
    // --sweep-catalog: the same for everything Buy mode sells, bought and sold
    // again in turn on the lot. --sweep-part i/n does only the i-th of n parts,
    // --sweep-only TEXT only objects whose model has it in its name.
    bool sweep_catalog = false;
    int sweep_part = 1, sweep_parts = 1;
    int sweep_from = 1; // the catalog object to start at
    std::string sweep_only;
    // --sweep-as AGE: by the family's first toddler, child, teen, adult or
    // elder (an adult otherwise). --sweep-socials: instead, every social with
    // everyone else at home, accepted and rejected.
    std::string sweep_as;
    bool sweep_socials = false;
    int draw_every = 0; // --draw-every: draw the lot only every Nth frame (0: every frame; a sweep, 60)
};

class Application {
public:
    // Returns a process exit code.
    int run(const LaunchOptions& options);

private:
    int32_t m_launch_lot = 0; // --lot: opened once the neighborhood has loaded
    bool m_launch_family_tree = false; // --family-tree: opened once a Sim is picked on the lot
    bool init(const LaunchOptions& options);
    void load_content();
    void load_lighting();
    // Puts the Options pages' settings into effect (volumes, lighting, shadows, edge scrolling).
    void apply_settings();
    std::filesystem::path m_config_path = "config.json";
    void shutdown();
    void main_loop(const LaunchOptions& options);
    void render();
    // Where each frame's time goes, written to the log every few seconds.
    struct FrameTimes {
        int frames = 0;
        uint64_t update_ns = 0, scene_ns = 0, render_ns = 0, swap_ns = 0, idle_ns = 0;
        // Drawing past the 3D scene: the panels (and the pie menu), and the lab's marks.
        uint64_t hud_ns = 0, lab_ns = 0;
        // What the graphics card itself spent on the 3D scene and on the 2D
        // over it, from timer queries read back a few frames later.
        uint64_t gpu_scene_ns = 0, gpu_2d_ns = 0;
        int gpu_frames = 0;
        uint64_t since_ns = 0;
    } m_times;
    // The timer queries for the graphics card's times: a ring of frames,
    // each with one for the 3D scene and one for the 2D.
    static constexpr int kGpuTimerFrames = 4;
    unsigned m_gpu_timers[kGpuTimerFrames][2] = {};
    bool m_gpu_timer_used[kGpuTimerFrames] = {};
    int m_gpu_timer_frame = 0;
    void read_gpu_timers();
    void report_frame_times(uint64_t now_ns);
    // An object's pie menu over the lot view, when one is open: the Sim's
    // head, then the game's buttons around it.
    void draw_pie_menu(int pw, int ph);
    void draw_lab_overlay(int pw, int ph);
    std::unique_ptr<PieMenuView> m_pie_view;
    // The pie menu takes the mouse while it is open: true when it took the event.
    bool pie_event(const SDL_Event& ev);
    void on_menu_button(uint32_t id);
    void save_screenshot(const std::filesystem::path& path);
    void to_layout(float wx, float wy, float& lx, float& ly) const;

    Config m_config;
    Window m_window;
    GameInstall m_install; // base game and the packs found with it, in load order
    ResourceIndex m_resources;
    std::unique_ptr<gfx::Renderer2D> m_renderer;
    std::shared_ptr<ui::Font> m_font;
    ui::FontStyles m_font_styles;
    std::unique_ptr<ui::View> m_main_menu;
    std::unique_ptr<NeighborhoodChooser> m_chooser;
    std::unique_ptr<NeighborhoodView> m_hood_view;
    std::unique_ptr<LiveHud> m_live_hud;
    // The neighborhood screen's interface (puck, bins, lot cards and dialog, story).
    std::unique_ptr<NeighborhoodHud> m_hood_hud;
    bool m_hood_hud_captured = false; // a press began on the neighborhood panels
    bool m_over_hood_panel = false;
    std::set<std::string> m_hoods_visited; // the welcome story opens on the first visit
    // The neighborhood panels first: true when they took the event.
    bool hood_hud_event(const SDL_Event& ev, bool& running);
    void hood_hud_command(NeighborhoodHud::Command command, int32_t lot, bool& running);
    // Create New Family (Families bin): opens Create a Sim.
    void open_create_a_sim();
    std::unique_ptr<SoundSystem> m_sound;
    void update_music();
    void play_ui_sound(uint32_t event);
    bool m_hud_captured = false; // a press began on the live-mode panels
    bool m_over_live_panel = false; // the mouse is over the live-mode panels
    // The game's own mouse pointers, picked each frame for what a click would do.
    CursorSet m_cursors;
    void update_cursor(double dt);
    // Live-mode panels first: true when they took the event.
    bool hud_event(const SDL_Event& ev);
    // Does what the live mode control panel asked (leave the lot, take a snapshot, ...).
    void live_hud_action();
    bool m_snapshot_pending = false;
    void to_pixels(float wx, float wy, float& px, float& py) const;
    // The same in the in-game panels' units: pixels divided by the UI scale.
    void to_ui(float wx, float wy, float& px, float& py) const;
    float m_ui_scale = 1; // the Graphics page's UI Scale, for the in-game panels
    std::vector<Neighborhood> m_all_hoods;
    enum class Screen { MainMenu, Loading, Neighborhood, CreateASim };
    Screen m_screen = Screen::MainMenu;
    // Create a Sim, over whichever screen opened it.
    std::unique_ptr<CreateASim> m_cas;
    Screen m_cas_return = Screen::MainMenu;
    void close_create_a_sim();
    bool cas_event(const SDL_Event& ev);
    void open_neighborhood(const Neighborhood& hood);
    bool m_sdl_initialized = false;

    // The main menu as the game shows it: centred on its blurred neighborhood
    // backdrop, with a neighborhood's popup (Play, Close) over it.
    std::unique_ptr<gfx::Texture> m_menu_backdrop;
    std::unique_ptr<gfx::Texture> m_menu_shade; // dims the menu behind the popup
    float m_menu_x = 0, m_menu_y = 0; // where the menu's root is drawn (logical units)
    std::unique_ptr<NeighborhoodPreviewDialog> m_hood_preview;
    void show_hood_preview(const Neighborhood* hood); // null closes it
    // Loading a neighborhood: the loading screen stays up until the neighborhood
    // and every lot in it are built, so the neighborhood view doesn't stall later.
    std::unique_ptr<LoadingScreen> m_loading;
    std::optional<Neighborhood> m_loading_hood;
    int m_loading_stage = 0;
    void loading_step();
};

LaunchOptions parse_command_line(int argc, char** argv);

} // namespace genie
