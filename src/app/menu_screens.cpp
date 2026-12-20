#include "app/menu_screens.h"

#include "content/image.h"
#include "core/log.h"
#include "gfx/gl.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>

namespace genie {
namespace {

constexpr ResourceKey kPreviewLayout{type_ids::UIScript, 0xA99D8A11, 0x49001021, 0};
constexpr uint32_t kPreviewThumbnail = 0x2009;   // where the video plays
constexpr uint32_t kPreviewDescription = 0x2002;
constexpr uint32_t kPreviewName = 0x2003;
constexpr uint32_t kPreviewDelete = 0xB1;
constexpr uint32_t kPreviewPlay = 0xB2;
constexpr uint32_t kPreviewClose = 0xB3;

// Where an element is in its layout (the root's top left at 0, 0).
ui::Rect layout_rect(const ui::Element& e)
{
    ui::Rect r = e.area;
    for (const ui::Element* p = e.parent; p && p->parent; p = p->parent) {
        r.x += p->area.x;
        r.y += p->area.y;
    }
    return r;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

// --- VideoTexture ------------------------------------------------------------

bool VideoTexture::open(const std::filesystem::path& path)
{
    close();
    auto bytes = read_file(path);
    if (bytes.empty()) return false;
    ReiaVideo video;
    std::string error;
    if (!video.open(std::move(bytes), error)) {
        log::warn("Preview video {}: {}", path.string(), error);
        return false;
    }
    m_texture = m_renderer->create_texture(video.width(), video.height(), video.rgba().data());
    m_video = std::move(video);
    return true;
}

void VideoTexture::close()
{
    m_video.reset();
    m_texture.reset();
    m_time = 0;
}

void VideoTexture::update(double dt)
{
    if (!m_video || !m_texture) return;
    m_time += std::min(dt, 0.5);
    const double frame = 1.0 / std::max(1.0, m_video->fps());
    if (m_time < frame) return;
    // Frames build on each other, so none are skipped; a slow frame just plays late.
    m_time = std::fmod(m_time, frame);
    std::string error;
    if (!m_video->advance(error)) {
        log::warn("Preview video: {}", error);
        close();
        return;
    }
    m_renderer->update_texture(*m_texture, m_video->rgba().data());
}

// --- GameText ----------------------------------------------------------------

const StringTable* GameText::table(const std::string& package_file, uint32_t instance)
{
    const auto key = std::make_pair(package_file, instance);
    auto it = m_tables.find(key);
    if (it == m_tables.end()) {
        std::optional<StringTable> found;
        for (const auto& p : m_resources.packages()) {
            if (p->path().filename() != package_file) continue;
            for (const auto& e : p->entries()) {
                if (e.key.type != type_ids::TextList || e.key.instance != instance) continue;
                std::string error;
                if (auto d = p->read(e, error)) found = StringTable::parse(*d, error);
            }
        }
        it = m_tables.emplace(key, std::move(found)).first;
    }
    return it->second ? &*it->second : nullptr;
}

std::string GameText::get(const std::string& package_file, uint32_t instance, uint32_t index)
{
    const StringTable* t = table(package_file, instance);
    return t ? t->get(index, m_language).value_or("") : std::string{};
}

size_t GameText::count(const std::string& package_file, uint32_t instance)
{
    size_t n = 0;
    while (!get(package_file, instance, static_cast<uint32_t>(n)).empty()) ++n;
    return n;
}

// --- NeighborhoodPreviewDialog -------------------------------------------------

NeighborhoodPreviewDialog::NeighborhoodPreviewDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font,
    const ui::FontStyles* styles, uint8_t language)
    : m_renderer(renderer)
    , m_view(renderer, resources)
    , m_video(renderer)
{
    m_view.set_font(font, styles);
    m_view.set_language(language);
}

bool NeighborhoodPreviewDialog::load(std::string& error)
{
    if (!m_view.load(kPreviewLayout, error)) return false;
    // Deleting a neighborhood isn't done yet.
    if (ui::Element* del = m_view.find(kPreviewDelete)) del->set("winflag_enabled", "no");
    return true;
}

void NeighborhoodPreviewDialog::set_sound_handler(ui::View::SoundHandler handler) { m_view.set_sound_handler(std::move(handler)); }

void NeighborhoodPreviewDialog::open(const Neighborhood& hood)
{
    m_hood = hood;
    m_view.set_caption(kPreviewName, hood.name.empty() ? hood.info.prefix : hood.name);
    m_view.set_caption(kPreviewDescription, hood.description);
    // The video, or the neighborhood's still picture when it has none.
    auto reia = hood.package_path;
    reia.replace_extension(".reia");
    m_view.clear_image(0x2001);
    if (!m_video.open(reia)) {
        std::string error;
        if (auto img = decode_image(read_file(hood.thumbnail_path), error)) m_view.set_image(0x2001, img->width, img->height, img->rgba);
    }
}

void NeighborhoodPreviewDialog::close()
{
    m_hood.reset();
    m_video.close();
}

void NeighborhoodPreviewDialog::draw(float x, float y)
{
    if (!m_hood) return;
    m_view.set_offset(x, y);
    m_view.draw_at(x, y);
    if (const gfx::Texture* tex = m_video.texture()) {
        if (const ui::Element* frame = m_view.find(kPreviewThumbnail)) {
            const ui::Rect r = layout_rect(*frame);
            m_renderer->draw(*tex, nullptr, {x + r.x, y + r.y, r.w, r.h});
        }
    }
}

void NeighborhoodPreviewDialog::on_mouse_move(float x, float y)
{
    if (m_hood) m_view.on_mouse_move(x, y);
}

void NeighborhoodPreviewDialog::on_mouse_down(float x, float y)
{
    if (m_hood) m_view.on_mouse_down(x, y);
}

NeighborhoodPreviewDialog::Result NeighborhoodPreviewDialog::on_mouse_up(float x, float y)
{
    if (!m_hood) return Result::None;
    const auto id = m_view.on_mouse_up(x, y);
    if (id == kPreviewPlay) return Result::Play;
    if (id == kPreviewClose) return Result::Close;
    return Result::None;
}

// --- LoadingScreen -------------------------------------------------------------

struct LoadingScreen::Painter {
    gfx::Renderer2D* renderer = nullptr;
    ui::Font* font = nullptr;
    std::unique_ptr<VideoTexture> video;
    std::unique_ptr<gfx::Texture> thumbnail;
};

LoadingScreen::LoadingScreen(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, uint8_t language,
    std::filesystem::path font_path)
    : m_renderer(renderer)
    , m_font(font)
    , m_font_path(std::move(font_path))
    , m_text(resources, language)
{
}

LoadingScreen::~LoadingScreen() { stop_thread(); }

void LoadingScreen::start(const Neighborhood& hood)
{
    m_name = hood.name.empty() ? hood.info.prefix : hood.name;
    m_progress = 0;
    m_time = 0;
    m_video_path = hood.package_path;
    m_video_path.replace_extension(".reia");
    std::string error;
    m_thumbnail.reset();
    if (auto img = decode_image(read_file(hood.thumbnail_path), error)) m_thumbnail = std::move(*img);
    // The game's own words, read here: the loading thread doesn't touch the packages.
    m_loading_word = m_text.get("Neighborhood.package", 0x84, 0x0F);
    if (m_loading_word.empty()) m_loading_word = "Loading";
    m_messages.clear();
    for (uint32_t i = 0;; ++i) {
        std::string line = m_text.get("UIText.package", 0xAF, i);
        if (line.empty()) break;
        m_messages.push_back(std::move(line));
    }
    // The game's loading lines ("Reticulating 3-Dimensional Splines"), from a random one.
    m_message = m_messages.empty() ? 0
        : static_cast<size_t>(std::hash<std::string>{}(m_name) + static_cast<size_t>(std::chrono::steady_clock::now().time_since_epoch().count())) % m_messages.size();
    // The fallback painter, for drawing from the main loop.
    m_main_painter = std::make_unique<Painter>();
    m_main_painter->renderer = m_renderer;
    m_main_painter->font = m_font;
    m_main_painter->video = std::make_unique<VideoTexture>(m_renderer);
    if (!m_main_painter->video->open(m_video_path) && m_thumbnail) {
        m_main_painter->thumbnail = m_renderer->create_texture(m_thumbnail->width, m_thumbnail->height, m_thumbnail->rgba.data());
    }
}

bool LoadingScreen::start_thread(SDL_Window* window, int width, int height)
{
    stop_thread();
    SDL_GLContextState* main = SDL_GL_GetCurrentContext();
    if (!window || !main) return false;
    // A second context sharing the main one's objects; creating it makes it current, so switch back.
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    m_context = SDL_GL_CreateContext(window);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!m_context) {
        log::warn("Loading screen drawn between loading steps (no second OpenGL context: {})", SDL_GetError());
        SDL_GL_MakeCurrent(window, main);
        return false;
    }
    SDL_GL_MakeCurrent(window, main);
    m_stop = false;
    set_size(width, height);
    m_thread = std::thread([this, window, width, height] { run(window, m_context, width, height); });
    return true;
}

void LoadingScreen::stop_thread()
{
    if (!m_thread.joinable()) return;
    m_stop = true;
    m_thread.join();
    if (m_context) SDL_GL_DestroyContext(m_context);
    m_context = nullptr;
}

void LoadingScreen::run(SDL_Window* window, SDL_GLContextState* context, int width, int height)
{
    if (!SDL_GL_MakeCurrent(window, context)) {
        log::warn("Loading screen thread: {}", SDL_GetError());
        return;
    }
    SDL_GL_SetSwapInterval(1);
    {
        gfx::Renderer2D renderer;
        std::string error;
        if (renderer.init(error)) {
            renderer.set_logical_size(static_cast<float>(width), static_cast<float>(height));
            Painter painter;
            painter.renderer = &renderer;
            std::unique_ptr<ui::Font> font = m_font_path.empty() ? nullptr : ui::Font::load(&renderer, m_font_path, error);
            painter.font = font.get();
            painter.video = std::make_unique<VideoTexture>(&renderer);
            if (!painter.video->open(m_video_path) && m_thumbnail) {
                painter.thumbnail = renderer.create_texture(m_thumbnail->width, m_thumbnail->height, m_thumbnail->rgba.data());
            }
            auto last = std::chrono::steady_clock::now();
            double time = 0, longest = 0;
            int frames = 0;
            while (!m_stop) {
                const auto now = std::chrono::steady_clock::now();
                const double dt = std::chrono::duration<double>(now - last).count();
                last = now;
                if (frames++ > 0) longest = std::max(longest, dt);
                time += dt;
                painter.video->update(dt);
                // The window may have been resized since the last frame.
                const int nw = m_width.load(), nh = m_height.load();
                if (nw > 0 && nh > 0 && (nw != width || nh != height)) {
                    width = nw;
                    height = nh;
                    renderer.set_logical_size(static_cast<float>(width), static_cast<float>(height));
                }
                gl::Viewport(0, 0, width, height);
                gl::ClearColor(0.0f, 33.0f / 255, 61.0f / 255, 1);
                gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
                paint(painter, width, height, time);
                SDL_GL_SwapWindow(window);
                // About 60 frames a second, whether or not the swap waits for the screen.
                const auto spent = std::chrono::steady_clock::now() - now;
                if (spent < std::chrono::milliseconds(16)) std::this_thread::sleep_for(std::chrono::milliseconds(16) - spent);
            }
            log::info("Loading screen: {} frames in {:.1f} s, longest gap {:.0f} ms", frames, time, longest * 1000);
            painter.video.reset();
            painter.thumbnail.reset();
            font.reset();
        } else {
            log::warn("Loading screen thread: {}", error);
        }
    } // the renderer's objects go while its context is current
    SDL_GL_MakeCurrent(window, nullptr);
}

void LoadingScreen::update(double dt)
{
    m_time += dt;
    if (m_main_painter && m_main_painter->video) m_main_painter->video->update(dt);
}

void LoadingScreen::draw(int width, int height)
{
    if (m_main_painter) paint(*m_main_painter, width, height, m_time);
}

void LoadingScreen::paint(Painter& painter, int width, int height, double time)
{
    gfx::Renderer2D* renderer = painter.renderer;
    ui::Font* font = painter.font;
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    renderer->begin(width, height);
    renderer->fill_rect({0, 0, w, h}, {0, 33, 61, 255});
    // A 4:3 panel in the middle, deep blue, lighter toward the centre.
    const float ph = std::floor(h * 0.74f), pw = std::floor(ph * 4 / 3);
    const float px = std::floor((w - pw) / 2), py = std::floor((h - ph) / 2);
    for (int i = 0; i < 24; ++i) {
        const float t = static_cast<float>(i) / 24;
        const float inset = t * ph * 0.45f;
        const auto c = static_cast<uint8_t>(40 + 90 * t);
        renderer->fill_rect({px + inset * 1.33f, py + inset, pw - 2 * inset * 1.33f, ph - 2 * inset},
            {static_cast<uint8_t>(10 + t * 20), static_cast<uint8_t>(60 + c / 2), static_cast<uint8_t>(120 + c), i == 0 ? uint8_t{255} : uint8_t{40}});
    }
    // A grid of tiles across the panel, brighter toward the middle, kept moving
    // while the neighborhood loads: a soft band of light sweeps across it, and
    // now and then a tile lights up on its own and fades.
    const float side = std::floor(ph * 0.42f);
    const float cell = std::floor(side / 3.2f), gap = std::floor(cell * 0.18f);
    const float cx = px + pw / 2, cy = py + ph * 0.2f + side / 2;
    const float t = static_cast<float>(time);
    // As many tiles as fit at about `cell` across, then stretched a little so the
    // grid fills the panel edge to edge, with the same gap all round.
    const int cols = std::max(1, static_cast<int>(std::lround((pw - gap) / (cell + gap))));
    const int rows = std::max(1, static_cast<int>(std::lround((ph - gap) / (cell + gap))));
    const float tile_w = (pw - gap * static_cast<float>(cols + 1)) / static_cast<float>(cols);
    const float tile_h = (ph - gap * static_cast<float>(rows + 1)) / static_cast<float>(rows);
    for (int row = 0; row < rows; ++row) {
        const float ty = std::floor(py + gap + static_cast<float>(row) * (tile_h + gap));
        const float th = std::floor(py + gap + static_cast<float>(row) * (tile_h + gap) + tile_h) - ty;
        for (int col = 0; col < cols; ++col) {
            const float tx = std::floor(px + gap + static_cast<float>(col) * (tile_w + gap));
            const float tw = std::floor(px + gap + static_cast<float>(col) * (tile_w + gap) + tile_w) - tx;
            const float d = std::hypot((tx + tw / 2 - cx) / pw, (ty + th / 2 - cy) / ph);
            float a = std::clamp(46.0f - d * 70.0f, 8.0f, 46.0f);
            // The sweep: a band moving down and across every few seconds.
            const float u = (tx - px) / pw + (ty - py) / ph;
            const float band = std::fmod(t * 0.35f, 2.6f) - 0.3f;
            const float sweep = std::max(0.0f, 1.0f - std::abs(u - band) * 4.0f);
            // Each tile's own flash, at its own time (a hash of its place).
            const uint32_t seed = static_cast<uint32_t>(row * 73856093) ^ static_cast<uint32_t>(col * 19349663);
            const float period = 3.0f + static_cast<float>(seed % 1000) / 250.0f;  // 3 to 7 s
            const float phase = std::fmod(t + static_cast<float>((seed >> 10) % 1000) / 100.0f, period);
            const float flash = phase < 0.9f ? std::sin(phase / 0.9f * 3.14159f) : 0.0f;
            a += sweep * 40.0f + flash * 70.0f;
            const auto alpha = static_cast<uint8_t>(std::clamp(a, 0.0f, 200.0f));
            // Lit tiles warm slightly toward white.
            const auto lift = static_cast<uint8_t>(std::clamp(150.0f + flash * 90.0f, 0.0f, 255.0f));
            renderer->fill_rect({tx, ty, tw, th}, {lift, 220, 255, alpha});
            if (flash > 0.05f) {
                // A thin glow around a lit tile.
                const float g = std::floor(std::min(tw, th) * 0.06f) + 1;
                renderer->fill_rect({tx - g, ty - g, tw + 2 * g, th + 2 * g},
                    {170, 240, 255, static_cast<uint8_t>(flash * 40.0f)});
            }
        }
    }
    // The neighborhood's video in a glowing square, pulsing gently.
    const float sx = std::floor(px + (pw - side) / 2), sy = std::floor(py + ph * 0.2f);
    const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(time * 2.5));
    for (int g = 6; g >= 1; --g) {
        const float grow = static_cast<float>(g) * 4;
        renderer->fill_rect({sx - grow, sy - grow, side + 2 * grow, side + 2 * grow},
            {120, 230, 255, static_cast<uint8_t>((7 - g) * (6 + 6 * pulse))});
    }
    renderer->fill_rect({sx - 3, sy - 3, side + 6, side + 6}, {200, 250, 255, 255});
    if (const gfx::Texture* tex = painter.video->texture()) renderer->draw(*tex, nullptr, {sx, sy, side, side});
    else if (painter.thumbnail) renderer->draw(*painter.thumbnail, nullptr, {sx, sy, side, side});
    else renderer->fill_rect({sx, sy, side, side}, {60, 170, 220, 255});

    if (font) {
        auto centered = [&](const std::string& s, float y, float size, ui::Color color) {
            const float tw = font->measure(s, size);
            font->draw(s, std::floor(px + (pw - tw) / 2), std::floor(y), size, color);
        };
        const std::string& loading = m_loading_word;
        float y = sy + side + ph * 0.06f;
        centered(loading.empty() ? "Loading" : loading, y, std::floor(ph * 0.045f), {225, 240, 255, 255});
        y += ph * 0.065f;
        centered(m_name, y, std::floor(ph * 0.085f), {255, 255, 255, 255});
        y += ph * 0.12f;
        // A new loading line every two and a half seconds.
        const std::string line = m_messages.empty() ? std::string() : m_messages[(m_message + static_cast<size_t>(time / 2.5)) % m_messages.size()];
        if (!line.empty()) centered(line + "...", y, std::floor(ph * 0.032f), {170, 210, 240, 255});
    }
    // The bar along the panel's foot.
    const float bw = pw * 0.5f, bh = 6, bx = px + (pw - bw) / 2, by = py + ph - ph * 0.06f;
    renderer->fill_rect({bx, by, bw, bh}, {10, 40, 80, 220});
    renderer->fill_rect({bx, by, std::floor(bw * std::clamp(m_progress.load(), 0.0f, 1.0f)), bh}, {120, 230, 255, 255});
    renderer->flush();
}

} // namespace genie
