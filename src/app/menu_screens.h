#pragma once

#include "content/neighborhood.h"
#include "content/image.h"
#include "content/reia.h"
#include "content/resource_index.h"
#include "content/string_table.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct SDL_Window;
struct SDL_GLContextState;

namespace genie {

// A neighborhood's animated preview (<prefix>_Neighborhood.reia) as a texture
// that plays at the video's own frame rate and loops.
class VideoTexture {
public:
    explicit VideoTexture(gfx::Renderer2D* renderer) : m_renderer(renderer) {}
    // False when the file is missing or unreadable (the texture stays empty).
    bool open(const std::filesystem::path& path);
    void close();
    // Moves the video on by `dt` seconds.
    void update(double dt);
    const gfx::Texture* texture() const { return m_texture.get(); }

private:
    gfx::Renderer2D* m_renderer;
    std::optional<ReiaVideo> m_video;
    std::unique_ptr<gfx::Texture> m_texture;
    double m_time = 0;
};

// Strings from the game's text packages (Text/*.package keep their tables in
// group 0xFFFFFFFF, so they're found by package name).
class GameText {
public:
    GameText(const ResourceIndex& resources, uint8_t language) : m_resources(resources), m_language(language) {}
    std::string get(const std::string& package_file, uint32_t instance, uint32_t index);
    size_t count(const std::string& package_file, uint32_t instance);

private:
    const StringTable* table(const std::string& package_file, uint32_t instance);
    const ResourceIndex& m_resources;
    uint8_t m_language;
    std::map<std::pair<std::string, uint32_t>, std::optional<StringTable>> m_tables;
};

// The main menu's neighborhood popup (layout 0x49001021): the neighborhood's
// name, its preview video and its description, with Play and Close. It is
// drawn over the menu, at the menu's place.
class NeighborhoodPreviewDialog {
public:
    enum class Result { None, Play, Close };

    NeighborhoodPreviewDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font,
        const ui::FontStyles* styles, uint8_t language);
    bool load(std::string& error);
    void set_sound_handler(ui::View::SoundHandler handler);

    void open(const Neighborhood& hood);
    void close();
    bool is_open() const { return m_hood.has_value(); }
    const Neighborhood* neighborhood() const { return m_hood ? &*m_hood : nullptr; }

    void update(double dt) { m_video.update(dt); }
    // At the menu's place (`x`, `y` in logical units, where the menu's root is drawn).
    void draw(float x, float y);
    void on_mouse_move(float x, float y);
    void on_mouse_down(float x, float y);
    Result on_mouse_up(float x, float y);

private:
    gfx::Renderer2D* m_renderer;
    ui::View m_view;
    VideoTexture m_video;
    std::optional<Neighborhood> m_hood;
};

// The screen shown while a neighborhood loads: its preview video in a glowing
// frame, "Loading" and the neighborhood's name, a line from the game's own
// list of loading messages, and a bar that fills as the neighborhood loads.
//
// Loading blocks the main thread for up to most of a second at a time (a big
// lot takes that long to build), so the screen draws itself on a thread of its
// own, with its own OpenGL context on the same window: the video stays smooth
// whatever the loading is doing. Without a second context it falls back to
// being drawn by the main loop between loading steps.
class LoadingScreen {
public:
    LoadingScreen(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, uint8_t language,
        std::filesystem::path font_path);
    ~LoadingScreen();

    // Gathers what the screen shows (on the main thread: the game's text and the
    // neighborhood's files).
    void start(const Neighborhood& hood);
    // Starts drawing on its own thread, `width` x `height` pixels. False if a
    // second OpenGL context isn't available (then use update() and draw()).
    bool start_thread(SDL_Window* window, int width, int height);
    // Stops the thread; the main thread's context is current again afterwards.
    void stop_thread();
    bool threaded() const { return m_thread.joinable(); }

    void set_progress(float progress) { m_progress.store(progress); }
    // The window's new size in pixels (from the main thread, when it changes):
    // the screen's own thread lays itself out again at that size.
    void set_size(int width, int height)
    {
        m_width.store(width);
        m_height.store(height);
    }
    // Without a thread: moves the video on and draws with the main renderer.
    void update(double dt);
    void draw(int width, int height);

private:
    struct Painter; // a renderer, font and video for one thread
    void paint(Painter& painter, int width, int height, double time);
    void run(SDL_Window* window, SDL_GLContextState* context, int width, int height);

    gfx::Renderer2D* m_renderer;
    ui::Font* m_font;
    std::filesystem::path m_font_path;
    GameText m_text;
    std::unique_ptr<Painter> m_main_painter; // the fallback, on the main thread
    // What the screen shows, gathered by start().
    std::string m_loading_word;
    std::vector<std::string> m_messages;
    std::string m_name;
    std::filesystem::path m_video_path;
    std::optional<Image> m_thumbnail;
    size_t m_message = 0;
    double m_time = 0;
    std::atomic<float> m_progress{0};
    std::atomic<int> m_width{0}, m_height{0};
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    SDL_GLContextState* m_context = nullptr;
};

} // namespace genie
