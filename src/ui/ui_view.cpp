#include "ui/ui_view.h"

#include "content/image.h"
#include "core/log.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace genie::ui {
namespace {

bool element_visible(const Element& e) { return e.get_bool("winflag_visible", true); }
// Plain buttons, and the panel-tab buttons (class 0xa8dadfab) drawn the same way.
// Other classes that are buttons say so (0x4ca92f03: the live mode panels' labels, which show tips).
bool is_button(const Element& e)
{
    return e.clsid == "GZWinBtn" || e.clsid == "0xa8dadfab" || e.get("iid") == std::optional<std::string_view>("IGZWinBtn");
}
// Plain images, and the game's own image classes (such as 0x68f29986, the options panel's back) that say so.
bool is_bitmap(const Element& e) { return e.clsid == "GZWinBMP" || e.get("iid") == std::optional<std::string_view>("IGZWinBMP"); }

Element* find_caption_in(Element& e, std::string_view caption)
{
    if (e.get("caption").value_or("") == caption) return &e;
    for (auto& c : e.children) {
        if (Element* found = find_caption_in(*c, caption)) return found;
    }
    return nullptr;
}

bool covered(const Element& e, float ox, float oy, float x, float y)
{
    if (!e.get_bool("winflag_visible", true)) return false;
    const Rect r{ox + e.area.x, oy + e.area.y, e.area.w, e.area.h};
    // Images and buttons count; empty holders and hidden tables don't.
    const bool solid = is_bitmap(e) || e.clsid == "GZWinBtn" || e.clsid == "0xa8dadfab" ||
                       (e.clsid == "GZWinGen" && e.has("image"));
    if (solid && r.contains(x, y)) return true;
    for (auto& c : e.children) {
        if (covered(*c, r.x, r.y, x, y)) return true;
    }
    return false;
}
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

void View::set_element_image(const Element* e, int width, int height, const std::vector<uint8_t>& rgba)
{
    m_element_images[e] = m_renderer->create_texture(width, height, rgba.data());
}

void View::set_latched(const Element* e, bool latched)
{
    if (latched) m_latched.insert(e);
    else m_latched.erase(e);
}

Element* View::find_caption(std::string_view caption)
{
    if (!m_script) return nullptr;
    for (auto& r : m_script->roots) {
        if (Element* e = find_caption_in(*r, caption)) return e;
    }
    return nullptr;
}

bool View::covers(float x, float y) const
{
    if (!m_script || !m_visible) return false;
    for (auto& r : m_script->roots) {
        if (covered(*r, m_offset_x - m_origin_x, m_offset_y - m_origin_y, x, y)) return true;
    }
    return false;
}

bool View::load(const ResourceKey& key, std::string& error)
{
    auto data = m_resources.read(key, error);
    if (!data) return false;
    return load_text(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()), error);
}

bool View::load_text(std::string_view text, std::string& error)
{
    auto script = Script::parse(text, error);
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
            // Magenta is the game's see-through colour, whatever its alpha
            // says (some icons keep it opaque round their edges).
            for (size_t i = 0; i + 3 < img->rgba.size(); i += 4) {
                if (img->rgba[i] == 255 && img->rgba[i + 1] == 0 && img->rgba[i + 2] == 255) img->rgba[i + 3] = 0;
            }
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
    if (auto it = m_text_overrides.find(&e); it != m_text_overrides.end()) return it->second;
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
    // The element's style's own font (face and weight), else the view's.
    const std::string_view style = e.get("font").value_or("");
    Font* font = m_styles && m_styles->font(style) ? m_styles->font(style) : m_font;
    if (!font) return;
    const bool button = is_button(e);
    if (button && !e.get_bool("showcaption", true)) return;
    const std::string text = caption(e);
    if (text.empty()) return;

    const float size = m_styles ? m_styles->size(style, 12.0f) : 12.0f;
    Color color{255, 255, 255, 255};
    if (button) {
        const char* key = !enabled(e) ? "colorfontdisabled" : hovered ? "colorfonthilited" : "colorfontnormal";
        color = e.get_color(key).value_or(color);
    } else if (e.clsid == "GZWinTextEdit") {
        // Text boxes colour their text with the normal font colour.
        color = e.get_color("colorfontnormal").value_or(e.get_color("forecolor").value_or(color));
    } else {
        color = e.get_color("forecolor").value_or(color);
    }

    // Split on explicit newlines; with wrapped=yes, long lines break between
    // words to fit the box (less its gutters).
    const auto gutters = e.get_numbers("gutters");
    const float gutter = gutters.empty() ? 0.0f : gutters[0];
    const bool wrapped = e.get_bool("wrapped", false);
    // A text box with a vertical scrollbar keeps its text clear of the bar (12 pixels).
    const float bar = e.get_bool("vscrollbar", false) ? 12.0f : 0.0f;
    const float room = box.w - 2 * gutter - bar;
    std::vector<std::string_view> lines;
    std::string_view rest = text;
    while (true) {
        const size_t nl = rest.find('\n');
        std::string_view line = rest.substr(0, nl);
        while (wrapped && room > 0 && font->measure(line, size) > room) {
            // The longest run of whole words that fits (at least one word).
            size_t cut = std::string_view::npos;
            for (size_t sp = line.find(' '); sp != std::string_view::npos; sp = line.find(' ', sp + 1)) {
                if (font->measure(line.substr(0, sp), size) > room) break;
                cut = sp;
            }
            if (cut == std::string_view::npos) cut = line.find(' ');
            if (cut == std::string_view::npos) break;
            lines.push_back(line.substr(0, cut));
            line.remove_prefix(cut + 1);
        }
        lines.push_back(line);
        if (nl == std::string_view::npos) break;
        rest.remove_prefix(nl + 1);
    }

    const float lh = font->line_height(size);
    const float block_h = lh * static_cast<float>(lines.size());
    const std::string_view align = e.get("align").value_or(button ? "center" : "lefttop");
    float y = box.y;
    // Buttons, centred text and one-line text boxes (the chooser's names) sit in the middle of their box.
    const bool one_line_box = e.clsid == "GZWinTextEdit" && e.get_bool("singleline", false);
    // An alignment names the across part, then the up-and-down part
    // ("leftcenter", "centertop"); "center" alone is both.
    const std::string_view upright = align.starts_with("left") ? align.substr(4) : align.starts_with("right") ? align.substr(5)
        : align.starts_with("center") && align.size() > 6 ? align.substr(6) : align;
    // A radio or check button's caption follows its box, from the left.
    const bool left = align.starts_with("left") || (button && e.get("style").value_or("") == "radiocheck");
    const bool right = !left && align.starts_with("right");
    if (upright.find("center") != std::string_view::npos || button || one_line_box) y = box.y + (box.h - block_h) / 2;
    else if (upright.find("bottom") != std::string_view::npos) y = box.y + box.h - gutter - block_h;

    for (auto line : lines) {
        // Wrapped text that runs past the bottom of its box is cut off.
        if (wrapped && y + lh > box.y + box.h + 2) break;
        const float w = font->measure(line, size);
        float x = box.x + (right ? -gutter : gutter);
        if (!left && !right && align.starts_with("center")) x = box.x + (box.w - w) / 2;
        else if (right) x = box.x + box.w - w;
        font->draw(line, std::floor(x), std::floor(y), size, color);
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
    // A radio or check button: its image at its own size on the left, the caption after it.
    const bool radio = is_button(e) && e.get("style").value_or("") == "radiocheck";
    gfx::FRect text_box = dst;

    if (e.clsid == "GZWinFlatRect") {
        if (auto c = e.get_color("fillcolor"); c && e.get("style").value_or("") != "nofill") {
            m_renderer->fill_rect(dst, gfx::Color{c->r, c->g, c->b, c->a});
        }
    } else if (auto eo = m_element_images.find(&e); eo != m_element_images.end()) {
        if (eo->second) m_renderer->draw(*eo->second, nullptr, dst);
    } else if (auto part = m_parts.find(&e); part != m_parts.end()) {
        if (const gfx::Texture* tex = texture(part->second.first)) m_renderer->draw(*tex, &part->second.second, dst);
    } else if (auto ov = m_image_overrides.find(e.id); ov != m_image_overrides.end() && !is_button(e)) {
        if (ov->second) m_renderer->draw(*ov->second, nullptr, dst);
    } else if (is_bitmap(e) || e.clsid == "GZWinGen" || is_button(e)) {
        if (auto key = e.get_image("image")) {
            if (const gfx::Texture* tex = texture(*key)) {
                const float tw = static_cast<float>(tex->width());
                const float th = static_cast<float>(tex->height());
                gfx::FRect src{0, 0, tw, th};
                if (is_button(e)) {
                    // Button images are strips of 4 states: disabled, normal, pressed, hover.
                    // A radio button's strip has them twice: unpicked, then picked.
                    src.w = tw / (radio ? 8 : 4);
                    int frame = 1;
                    if (!enabled(e)) frame = 0;
                    else if (&e == m_pressed && &e == m_hover) frame = 2;
                    else if (m_latched.contains(&e) && !radio) frame = 2;
                    else if (&e == m_hover) frame = 3;
                    if (radio && m_latched.contains(&e)) frame += 4;
                    src.x = src.w * frame;
                }
                if (!is_button(e) && e.get_bool("edgeimage", false)) {
                    // An edge image is drawn in nine pieces, as the game does: its corners
                    // at their own size and its middle row and column stretched to fill,
                    // so the soft rounded edge stays thin and crisp at any panel size.
                    const float cx = std::min(std::floor((tw - 1) / 2), std::floor(dst.w / 2));
                    const float cy = std::min(std::floor((th - 1) / 2), std::floor(dst.h / 2));
                    const float sx[4] = {0, cx, tw - cx, tw}, sy[4] = {0, cy, th - cy, th};
                    const float dx[4] = {dst.x, dst.x + cx, dst.x + dst.w - cx, dst.x + dst.w};
                    const float dy[4] = {dst.y, dst.y + cy, dst.y + dst.h - cy, dst.y + dst.h};
                    for (int row = 0; row < 3; ++row) {
                        for (int col = 0; col < 3; ++col) {
                            const gfx::FRect piece_src{sx[col], sy[row], sx[col + 1] - sx[col], sy[row + 1] - sy[row]};
                            const gfx::FRect piece_dst{dx[col], dy[row], dx[col + 1] - dx[col], dy[row + 1] - dy[row]};
                            if (piece_src.w > 0 && piece_src.h > 0 && piece_dst.w > 0 && piece_dst.h > 0) {
                                m_renderer->draw(*tex, &piece_src, piece_dst);
                            }
                        }
                    }
                } else if (auto fill = m_fills.find(&e); fill != m_fills.end()) {
                    // A bar: only part of its image, cut from the source and the screen alike.
                    const auto [from, to, vertical] = fill->second;
                    const float a = std::clamp(std::min(from, to), 0.0f, 1.0f), b = std::clamp(std::max(from, to), 0.0f, 1.0f);
                    gfx::FRect s = src, d = dst;
                    if (vertical) {
                        // Up from the bottom.
                        s.y = src.y + src.h * (1 - b);
                        s.h = src.h * (b - a);
                        d.y = dst.y + dst.h * (1 - b);
                        d.h = dst.h * (b - a);
                    } else {
                        s.x = src.x + src.w * a;
                        s.w = src.w * (b - a);
                        d.x = dst.x + dst.w * a;
                        d.w = dst.w * (b - a);
                    }
                    if (d.w > 0 && d.h > 0) m_renderer->draw(*tex, &s, d);
                } else if (radio) {
                    const gfx::FRect box{dst.x, dst.y + std::floor((dst.h - src.h) / 2), src.w, src.h};
                    m_renderer->draw(*tex, &src, box);
                    text_box = {dst.x + src.w + 2, dst.y, std::max(0.0f, dst.w - src.w - 2), dst.h};
                } else {
                    // A picture's own see-through-ness, 0-255 (the Needs panel's trend arrows).
                    gfx::Color tint;
                    if (auto alpha = e.get("alpha"); alpha && !alpha->empty()) {
                        tint.a = static_cast<uint8_t>(std::clamp(std::atoi(std::string(*alpha).c_str()), 0, 255));
                    }
                    m_renderer->draw(*tex, &src, dst, tint);
                }
            }
        } else if (is_bitmap(e) && std::min(dst.w, dst.h) == 1) {
            // A bitmap with no picture, a pixel thin, is a rule: a line in its color.
            if (auto c = e.get_color("fillcolor")) m_renderer->fill_rect(dst, gfx::Color{c->r, c->g, c->b, c->a});
        }
    }

    if (m_scrollbars && is_scrollbar(e)) draw_scrollbar(e, dst);
    if (e.clsid == "GZWinText" || e.clsid == "GZWinTextEdit" || is_button(e)) {
        draw_text(e, text_box, &e == m_hover);
    }
    if (m_custom_draw) m_custom_draw(e, dst.x, dst.y, dst.w, dst.h);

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
    if ((is_button(e) || (m_scrollbars && is_scrollbar(e))) && enabled(e) && r.contains(x, y)) return &e;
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

void View::on_mouse_move(float x, float y)
{
    m_hover = hit_test(x, y);
    drag_to(x, y);
}

namespace {
// A sound reference is written {group,instance}; the instance names the event.
std::optional<uint32_t> sound_event(const Element& e, std::string_view key)
{
    auto v = e.get(key);
    if (!v) return std::nullopt;
    const auto comma = v->rfind(',');
    if (comma == std::string_view::npos) return std::nullopt;
    uint32_t out = 0;
    bool any = false;
    for (char c : v->substr(comma + 1)) {
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else if (any) break;
        else continue;
        out = out << 4 | static_cast<uint32_t>(d);
        any = true;
    }
    if (!any || out == 0) return std::nullopt;
    return out;
}
} // namespace

bool View::is_scrollbar(const Element& e)
{
    return e.clsid == "GZWinScrollbar2" || e.get("iid") == std::optional<std::string_view>("IGZWinScrollbar2");
}

namespace {
float number_of(const Element& e, std::string_view key, float fallback)
{
    const auto v = e.get(key);
    if (!v || v->empty()) return fallback;
    const std::string text(*v);
    char* end = nullptr;
    const float f = std::strtof(text.c_str(), &end);
    return end == text.c_str() ? fallback : f;
}

// A scrollbar's lowest and highest value.
std::pair<float, float> scroll_range(const Element& e)
{
    const float lo = number_of(e, "minvalue", 0);
    const float hi = number_of(e, "maxvalue", 100) - number_of(e, "visiblerange", 0);
    return {lo, std::max(lo, hi)};
}

bool vertical_bar(const Element& e) { return e.get("orientation").value_or("") == "vertical"; }
} // namespace

float View::scroll_value(const Element& e) const
{
    if (auto it = m_scroll_values.find(&e); it != m_scroll_values.end()) return it->second;
    const auto [lo, hi] = scroll_range(e);
    return std::clamp(number_of(e, "value", lo), lo, hi);
}

void View::set_scroll_value(const Element* e, float value)
{
    if (!e) return;
    const auto [lo, hi] = scroll_range(*e);
    m_scroll_values[e] = std::clamp(value, lo, hi);
}

float View::scroll_fraction(const Element& e) const
{
    const auto [lo, hi] = scroll_range(e);
    return hi > lo ? (scroll_value(e) - lo) / (hi - lo) : 0.0f;
}

void View::set_scroll_fraction(const Element* e, float fraction)
{
    if (!e) return;
    const auto [lo, hi] = scroll_range(*e);
    set_scroll_value(e, lo + std::clamp(fraction, 0.0f, 1.0f) * (hi - lo));
}

std::optional<Rect> View::screen_rect(const Element* target) const
{
    if (!m_script || !target) return std::nullopt;
    std::optional<Rect> out;
    std::function<void(const Element&, float, float)> walk = [&](const Element& e, float ox, float oy) {
        if (out) return;
        const Rect r{ox + e.area.x, oy + e.area.y, e.area.w, e.area.h};
        if (&e == target) {
            out = r;
            return;
        }
        for (auto& c : e.children) walk(*c, r.x, r.y);
    };
    for (auto& r : m_script->roots) walk(*r, m_offset_x - m_origin_x, m_offset_y - m_origin_y);
    return out;
}

void View::drag_to(float x, float y)
{
    if (!m_dragging) return;
    // The thumb's middle follows the mouse, kept within the bar.
    const bool vertical = vertical_bar(*m_dragging);
    const float length = vertical ? m_drag_rect.h : m_drag_rect.w;
    const float thumb = std::min(36.0f, length / 3);
    const float along = (vertical ? y - m_drag_rect.y : x - m_drag_rect.x) - thumb / 2;
    set_scroll_fraction(m_dragging, length > thumb ? along / (length - thumb) : 0.0f);
}

void View::draw_scrollbar(const Element& e, const gfx::FRect& dst)
{
    const bool vertical = vertical_bar(e);
    // The groove: its rounded ends at their own size, the middle stretched.
    if (auto key = e.get_image("containerimage")) {
        if (const gfx::Texture* tex = texture(*key)) {
            const float tw = static_cast<float>(tex->width()), th = static_cast<float>(tex->height());
            if (vertical) {
                const float cap = std::min(std::floor(tw / 2), std::floor(dst.h / 2));
                const gfx::FRect s[3] = {{0, 0, tw, cap}, {0, cap, tw, th - 2 * cap}, {0, th - cap, tw, cap}};
                const gfx::FRect d[3] = {{dst.x, dst.y, dst.w, cap}, {dst.x, dst.y + cap, dst.w, dst.h - 2 * cap},
                    {dst.x, dst.y + dst.h - cap, dst.w, cap}};
                for (int i = 0; i < 3; ++i) m_renderer->draw(*tex, &s[i], d[i]);
            } else {
                const float cap = std::min(std::floor(th / 2), std::floor(dst.w / 2));
                const gfx::FRect s[3] = {{0, 0, cap, th}, {cap, 0, tw - 2 * cap, th}, {tw - cap, 0, cap, th}};
                const gfx::FRect d[3] = {{dst.x, dst.y, cap, dst.h}, {dst.x + cap, dst.y, dst.w - 2 * cap, dst.h},
                    {dst.x + dst.w - cap, dst.y, cap, dst.h}};
                for (int i = 0; i < 3; ++i) m_renderer->draw(*tex, &s[i], d[i]);
            }
        }
    }
    // The thumb: a strip of four states (disabled, normal, held, under the mouse).
    if (auto key = e.get_image("thumbimage")) {
        if (const gfx::Texture* tex = texture(*key)) {
            const float tw = static_cast<float>(tex->width()), th = static_cast<float>(tex->height());
            int frame = 1;
            if (!enabled(e)) frame = 0;
            else if (&e == m_dragging) frame = 2;
            else if (&e == m_hover) frame = 3;
            const float length = vertical ? dst.h : dst.w;
            const float thumb = std::min(36.0f, length / 3);
            const float at = scroll_fraction(e) * (length - thumb);
            if (vertical) {
                const float fw = tw / 4;
                const float cap = std::min(std::floor(fw / 2), std::floor(thumb / 2));
                const float sx = fw * static_cast<float>(frame);
                const gfx::FRect s[3] = {{sx, 0, fw, cap}, {sx, cap, fw, th - 2 * cap}, {sx, th - cap, fw, cap}};
                const float y0 = dst.y + at;
                const gfx::FRect d[3] = {{dst.x, y0, dst.w, cap}, {dst.x, y0 + cap, dst.w, thumb - 2 * cap}, {dst.x, y0 + thumb - cap, dst.w, cap}};
                for (int i = 0; i < 3; ++i) m_renderer->draw(*tex, &s[i], d[i]);
            } else {
                const float fh = th / 4;
                const float cap = std::min(std::floor(fh / 2), std::floor(thumb / 2));
                const float sy = fh * static_cast<float>(frame);
                const gfx::FRect s[3] = {{0, sy, cap, fh}, {cap, sy, tw - 2 * cap, fh}, {tw - cap, sy, cap, fh}};
                const float x0 = dst.x + at;
                const gfx::FRect d[3] = {{x0, dst.y, cap, dst.h}, {x0 + cap, dst.y, thumb - 2 * cap, dst.h}, {x0 + thumb - cap, dst.y, cap, dst.h}};
                for (int i = 0; i < 3; ++i) m_renderer->draw(*tex, &s[i], d[i]);
            }
        }
    }
}

std::optional<uint32_t> View::on_mouse_down(float x, float y)
{
    m_pressed = hit_test(x, y);
    if (m_pressed && is_scrollbar(*m_pressed)) {
        // A slider: held and dragged, without a click's sound.
        m_dragging = m_pressed;
        m_drag_rect = screen_rect(m_dragging).value_or(Rect{});
        drag_to(x, y);
        return std::nullopt;
    }
    if (m_pressed && m_sound) {
        if (auto ev = sound_event(*m_pressed, "btnclicksnd")) m_sound(*ev);
        else if (!m_pressed->has("btnupsnd")) m_sound(kDefaultClickSound);
    }
    if (m_pressed && m_pressed->get_bool("triggerondown")) return m_pressed->id;
    return std::nullopt;
}

std::optional<uint32_t> View::on_mouse_up(float x, float y)
{
    if (m_dragging) {
        drag_to(x, y);
        m_clicked = m_dragging;
        m_dragging = nullptr;
        m_pressed = nullptr;
        return m_clicked->id;
    }
    const Element* released = hit_test(x, y);
    const Element* pressed = m_pressed;
    m_pressed = nullptr;
    m_clicked = nullptr;
    if (pressed && pressed == released && !pressed->get_bool("triggerondown")) {
        m_clicked = pressed;
        if (m_sound)
            if (auto ev = sound_event(*pressed, "btnupsnd")) m_sound(*ev);
        return pressed->id;
    }
    return std::nullopt;
}

} // namespace genie::ui
