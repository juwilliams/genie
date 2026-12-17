#include "ui/ui_view.h"

#include "content/image.h"
#include "core/log.h"

#include <cmath>
#include <string_view>
#include <vector>

namespace genie::ui {
namespace {

bool element_visible(const Element& e) { return e.get_bool("winflag_visible", true); }
bool is_button(const Element& e) { return e.clsid == "GZWinBtn"; }
bool enabled(const Element& e) { return e.get_bool("winflag_enabled", true); }

} // namespace

View::View(gfx::Renderer2D* renderer, const ResourceIndex& resources)
    : m_renderer(renderer)
    , m_resources(resources)
{
}

View::~View() = default;

void View::set_image(uint32_t id, int width, int height, const std::vector<uint8_t>& rgba)
{
    m_image_overrides[id] = m_renderer->create_texture(width, height, rgba.data());
}

void View::clear_image(uint32_t id)
{
    m_image_overrides.erase(id);
}

void View::set_caption(uint32_t id, std::string text) { m_caption_overrides[id] = std::move(text); }

bool View::load(const ResourceKey& key, std::string& error)
{
    auto data = m_resources.read(key, error);
    if (!data) return false;
    auto script = Script::parse(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()), error);
    if (!script) return false;
    if (script->roots.empty()) {
        error = "UI script has no elements";
        return false;
    }
    m_script = std::move(script);
    m_size = m_script->roots.front()->area;
    m_origin_x = m_size.x;
    m_origin_y = m_size.y;
    m_size.x = m_size.y = 0;
    m_stats.elements = m_script->element_count;
    m_hover = m_pressed = nullptr;
    return true;
}

const gfx::Texture* View::texture(const ResourceKey& key)
{
    if (auto it = m_textures.find(key); it != m_textures.end()) return it->second.get();

    std::unique_ptr<gfx::Texture> tex;
    std::string error;
    if (auto data = m_resources.read(key, error)) {
        if (auto img = decode_image(*data, error)) {
            tex = m_renderer->create_texture(img->width, img->height, img->rgba.data());
        }
    }
    if (tex) {
        ++m_stats.images_loaded;
    } else {
        ++m_stats.images_missing;
        log::debug("UI image {} unavailable: {}", key, error);
    }
    const gfx::Texture* raw = tex.get();
    m_textures[key] = std::move(tex);
    return raw;
}

const StringTable* View::table(const ResourceKey& key)
{
    auto it = m_tables.find(key);
    if (it == m_tables.end()) {
        std::string error;
        std::optional<StringTable> t;
        if (auto data = m_resources.read(key, error)) t = StringTable::parse(*data, error);
        if (!t) log::debug("String table {} unavailable: {}", key, error);
        it = m_tables.emplace(key, std::move(t)).first;
    }
    return it->second ? &*it->second : nullptr;
}

std::string View::caption(const Element& e)
{
    if (auto it = m_caption_overrides.find(e.id); it != m_caption_overrides.end()) return it->second;
    if (auto ref = e.get_string_ref("captionres")) {
        if (const StringTable* t = table(ref->table)) {
            if (auto s = t->get(ref->index, m_language)) return *s;
        }
    }
    return std::string(e.get("caption").value_or(""));
}

void View::draw_text(const Element& e, const gfx::FRect& box, bool hovered)
{
    if (!m_font) return;
    const bool button = is_button(e);
    if (button && !e.get_bool("showcaption", true)) return;
    const std::string text = caption(e);
    if (text.empty()) return;

    const float size = m_styles ? m_styles->size(e.get("font").value_or(""), 12.0f) : 12.0f;
    Color color{255, 255, 255, 255};
    if (button) {
        const char* key = !enabled(e) ? "colorfontdisabled" : hovered ? "colorfonthilited" : "colorfontnormal";
        color = e.get_color(key).value_or(color);
    } else {
        color = e.get_color("forecolor").value_or(color);
    }

    // Split on explicit newlines; long lines are not wrapped yet.
    std::vector<std::string_view> lines;
    std::string_view rest = text;
    while (true) {
        const size_t nl = rest.find('\n');
        lines.push_back(rest.substr(0, nl));
        if (nl == std::string_view::npos) break;
        rest.remove_prefix(nl + 1);
    }

    const float lh = m_font->line_height(size);
    const float block_h = lh * static_cast<float>(lines.size());
    const std::string_view align = e.get("align").value_or(button ? "center" : "lefttop");
    float y = box.y;
    if (align.find("center") != std::string_view::npos || button) y = box.y + (box.h - block_h) / 2;
    else if (align.find("bottom") != std::string_view::npos) y = box.y + box.h - block_h;

    for (auto line : lines) {
        const float w = m_font->measure(line, size);
        float x = box.x;
        if (align.find("center") != std::string_view::npos || button) x = box.x + (box.w - w) / 2;
        else if (align.find("right") != std::string_view::npos) x = box.x + box.w - w;
        m_font->draw(line, std::floor(x), std::floor(y), size, color);
        y += lh;
    }
}

void View::draw_at(float x, float y)
{
    if (!m_script || !m_visible) return;
    for (auto& root : m_script->roots) {
        draw_element(*root, x - m_origin_x, y - m_origin_y);
    }
}

void View::draw_element(const Element& e, float ox, float oy)
{
    if (!element_visible(e)) return;
    const gfx::FRect dst{ox + e.area.x, oy + e.area.y, e.area.w, e.area.h};

    if (e.clsid == "GZWinFlatRect") {
        if (auto c = e.get_color("fillcolor")) {
            m_renderer->fill_rect(dst, gfx::Color{c->r, c->g, c->b, c->a});
        }
    } else if (auto ov = m_image_overrides.find(e.id); ov != m_image_overrides.end() && !is_button(e)) {
        if (ov->second) m_renderer->draw(*ov->second, nullptr, dst);
    } else if (e.clsid == "GZWinBMP" || e.clsid == "GZWinGen" || is_button(e)) {
        if (auto key = e.get_image("image")) {
            if (const gfx::Texture* tex = texture(*key)) {
                const float tw = static_cast<float>(tex->width());
                const float th = static_cast<float>(tex->height());
                gfx::FRect src{0, 0, tw, th};
                if (is_button(e)) {
                    // Button images are strips of 4 states: disabled, normal, pressed, hover.
                    src.w = tw / 4;
                    int frame = 1;
                    if (!enabled(e)) frame = 0;
                    else if (&e == m_pressed && &e == m_hover) frame = 2;
                    else if (&e == m_hover) frame = 3;
                    src.x = src.w * frame;
                }
                m_renderer->draw(*tex, &src, dst);
            }
        }
    }

    if (e.clsid == "GZWinText" || e.clsid == "GZWinTextEdit" || is_button(e)) {
        draw_text(e, dst, &e == m_hover);
    }

    for (auto& child : e.children) {
        draw_element(*child, dst.x, dst.y);
    }
}

const Element* View::hit_test(const Element& e, float ox, float oy, float x, float y) const
{
    if (!element_visible(e)) return nullptr;
    const Rect r{ox + e.area.x, oy + e.area.y, e.area.w, e.area.h};
    // Children are drawn on top, so test them last-to-first first.
    for (auto it = e.children.rbegin(); it != e.children.rend(); ++it) {
        if (auto* hit = hit_test(**it, r.x, r.y, x, y)) return hit;
    }
    if (is_button(e) && enabled(e) && r.contains(x, y)) return &e;
    return nullptr;
}

const Element* View::hit_test(float x, float y) const
{
    if (!m_script || !m_visible) return nullptr;
    for (auto it = m_script->roots.rbegin(); it != m_script->roots.rend(); ++it) {
        if (auto* hit = hit_test(**it, m_offset_x - m_origin_x, m_offset_y - m_origin_y, x, y)) return hit;
    }
    return nullptr;
}

void View::on_mouse_move(float x, float y) { m_hover = hit_test(x, y); }

std::optional<uint32_t> View::on_mouse_down(float x, float y)
{
    m_pressed = hit_test(x, y);
    if (m_pressed && m_pressed->get_bool("triggerondown")) return m_pressed->id;
    return std::nullopt;
}

std::optional<uint32_t> View::on_mouse_up(float x, float y)
{
    const Element* released = hit_test(x, y);
    const Element* pressed = m_pressed;
    m_pressed = nullptr;
    if (pressed && pressed == released && !pressed->get_bool("triggerondown")) return pressed->id;
    return std::nullopt;
}

} // namespace genie::ui
