#include "app/family_tree_popup.h"

#include "content/image.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace genie {
namespace {

constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kLayout = 0x49065190;     // "Family Tree of %s"
constexpr uint32_t kTitle = 0xecacd249;
constexpr uint32_t kTreeArea = 0x00002000;   // "area for buttons"
constexpr uint32_t kCellTemplate = 0x0da1f074; // one Sim's button, as a pattern
constexpr uint32_t kOk = 0xcc33de1f;
constexpr uint32_t kVertical = 0x0d29fea8, kHorizontal = 0x2d29fec7;
// The cell's pictures: the backdrop behind the head shot, and the frame (four
// states side by side: disabled, normal, pressed or picked, under the mouse).
constexpr uint32_t kImageGroup = 0x499db772;
constexpr uint32_t kBackdrop = 0xab202055, kFrame = 0xab202060;
// Sizes as the game draws the tree: a Sim's button, the picked Sim's larger
// one, the step from one Sim to the next and from one row to the next.
constexpr float kCell = 44, kFocusCell = 56, kSlot = 70, kRowStep = 78, kMargin = 10;
// From a foot down to a couple's bar, and from a bar down to the children.
constexpr float kDrop = 10;
const gfx::Color kLine{116, 122, 184, 255};
const gfx::Color kDots{5, 6, 113, 255};

} // namespace

FamilyTreePopup::FamilyTreePopup(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
    uint8_t language)
    : m_renderer(renderer), m_resources(resources), m_font(font), m_styles(styles), m_language(language)
{
}

bool FamilyTreePopup::load(std::string& error)
{
    m_view = std::make_unique<ui::View>(m_renderer, m_resources);
    m_view->set_font(m_font, m_styles);
    m_view->set_language(m_language);
    m_view->set_sound_handler(m_sound);
    if (!m_view->load(ResourceKey{type_ids::UIScript, kUiGroup, kLayout, 0}, error)) {
        m_view.reset();
        return false;
    }
    m_view->enable_scrollbars(true);
    // The pattern cell is drawn once per Sim, here, not where the layout has it.
    if (ui::Element* cell = m_view->find(kCellTemplate)) cell->set("winflag_visible", "no");
    if (ui::Element* title = m_view->find(kTitle)) m_title = m_view->caption(*title);
    if (m_title.find("%s") == std::string::npos) m_title = "Family Tree of %s";
    return true;
}

void FamilyTreePopup::open(FamilyGraph graph, uint16_t focus)
{
    if (!m_view) return;
    m_graph = std::move(graph);
    m_faces.clear();
    m_no_face.clear();
    m_open = true;
    refocus(focus);
}

void FamilyTreePopup::close()
{
    m_open = false;
    m_hover = m_pressed = -1;
    m_placed.clear();
    m_faces.clear();
    m_no_face.clear();
}

void FamilyTreePopup::refocus(uint16_t focus)
{
    m_focus = focus;
    m_layout = lay_out_family_tree(m_graph, focus);
    m_hover = m_pressed = -1;
    m_placed.clear();
    // The scrollbars start in the middle, where the Sim is.
    m_view->set_scroll_fraction(m_view->find(kHorizontal), 0.5f);
    m_view->set_scroll_fraction(m_view->find(kVertical), 0.5f);
    std::string name;
    if (const FamilyGraph::Sim* s = m_graph.sim(focus); s && m_name) name = m_name(s->character);
    std::string title = m_title;
    if (const size_t at = title.find("%s"); at != std::string::npos) title.replace(at, 2, name);
    if (ui::Element* t = m_view->find(kTitle)) m_view->set_text(t, title);
    log::info("Family tree of {}: {} Sims", name.empty() ? std::string("a Sim") : name, m_layout.nodes.size());
}

const gfx::Texture* FamilyTreePopup::ui_texture(uint32_t instance)
{
    auto it = m_ui_textures.find(instance);
    if (it == m_ui_textures.end()) {
        std::unique_ptr<gfx::Texture> tex;
        std::string error;
        auto data = m_resources.read(ResourceKey{type_ids::Image, kImageGroup, instance, 0}, error);
        auto img = data ? decode_image(*data, error) : std::nullopt;
        if (img) tex = m_renderer->create_texture(img->width, img->height, img->rgba.data());
        else log::warn("Family tree picture {:08X} unavailable: {}", instance, error);
        it = m_ui_textures.emplace(instance, std::move(tex)).first;
    }
    return it->second.get();
}

const gfx::Texture* FamilyTreePopup::face(uint16_t id)
{
    if (auto it = m_faces.find(id); it != m_faces.end()) return it->second.get();
    if (m_no_face.contains(id)) return nullptr;
    const FamilyGraph::Sim* s = m_graph.sim(id);
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (!s || s->character.empty() || !m_portrait || !m_portrait(s->character, w, h, rgba) || w <= 0 || h <= 0) {
        m_no_face[id] = true;
        return nullptr;
    }
    // The dead in black and white.
    if (s->dead) {
        for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
            const auto grey = static_cast<uint8_t>((rgba[i] * 77 + rgba[i + 1] * 150 + rgba[i + 2] * 29) >> 8);
            rgba[i] = rgba[i + 1] = rgba[i + 2] = grey;
        }
    }
    auto tex = m_renderer->create_texture(w, h, rgba.data());
    const gfx::Texture* out = tex.get();
    m_faces[id] = std::move(tex);
    return out;
}

void FamilyTreePopup::place(int width, int height)
{
    const ui::Element* root = m_view->root();
    if (!root) return;
    // In the middle of the screen, as the game puts its dialogs.
    m_x = std::floor((static_cast<float>(width) - root->area.w) / 2);
    m_y = std::floor((static_cast<float>(height) - root->area.h) / 2);
    m_view->set_offset(m_x, m_y);
    m_clip = {m_x + 14, m_y + 34, 557, 297};
    if (const ui::Element* area = m_view->find(kTreeArea)) m_clip = {m_x + area->area.x, m_y + area->area.y, area->area.w, area->area.h};

    // The tree's size; when it's bigger than the area the scrollbars move it.
    const float content_w = (m_layout.right - m_layout.left) * kSlot + kFocusCell + 2 * kMargin;
    const float content_h = static_cast<float>(m_layout.bottom_row - m_layout.top_row) * kRowStep + kFocusCell + 2 * kMargin;
    auto origin = [&](float content, float area, float start, uint32_t bar) {
        const ui::Element* e = m_view->find(bar);
        if (content <= area) return start + (area - content) / 2;
        return start - (content - area) * (e ? m_view->scroll_fraction(*e) : 0.5f);
    };
    // The middle of the first slot and the first row.
    const float ox = origin(content_w, m_clip.w, m_clip.x, kHorizontal) + kMargin + kFocusCell / 2 - m_layout.left * kSlot;
    const float oy = origin(content_h, m_clip.h, m_clip.y, kVertical) + kMargin + kFocusCell / 2 - static_cast<float>(m_layout.top_row) * kRowStep;
    m_placed.clear();
    for (size_t i = 0; i < m_layout.nodes.size(); ++i) {
        const auto& n = m_layout.nodes[i];
        const float size = n.focus ? kFocusCell : kCell;
        const float cx = std::round(ox + n.x * kSlot), cy = std::round(oy + static_cast<float>(n.row) * kRowStep);
        m_placed.push_back({{cx - size / 2, cy - size / 2, size, size}, i});
    }
}

void FamilyTreePopup::fill(gfx::FRect r, gfx::Color c)
{
    const float x0 = std::max(r.x, m_clip.x), y0 = std::max(r.y, m_clip.y);
    const float x1 = std::min(r.x + r.w, m_clip.x + m_clip.w), y1 = std::min(r.y + r.h, m_clip.y + m_clip.h);
    if (x1 > x0 && y1 > y0) m_renderer->fill_rect({x0, y0, x1 - x0, y1 - y0}, c);
}

void FamilyTreePopup::blit(const gfx::Texture& t, gfx::FRect src, gfx::FRect dst)
{
    const float x0 = std::max(dst.x, m_clip.x), y0 = std::max(dst.y, m_clip.y);
    const float x1 = std::min(dst.x + dst.w, m_clip.x + m_clip.w), y1 = std::min(dst.y + dst.h, m_clip.y + m_clip.h);
    if (x1 <= x0 || y1 <= y0 || dst.w <= 0 || dst.h <= 0) return;
    // The same part of the picture as of the box.
    const float sx = src.w / dst.w, sy = src.h / dst.h;
    const gfx::FRect s{src.x + (x0 - dst.x) * sx, src.y + (y0 - dst.y) * sy, (x1 - x0) * sx, (y1 - y0) * sy};
    m_renderer->draw(t, &s, {x0, y0, x1 - x0, y1 - y0});
}

void FamilyTreePopup::draw(int width, int height)
{
    if (!m_open || !m_view) return;
    place(width, height);
    m_view->draw_at(m_x, m_y);

    auto box = [&](size_t node) -> const gfx::FRect& { return m_placed[node].box; };
    auto hline = [&](float x0, float x1, float y) { fill({std::min(x0, x1) - 1, y - 1, std::abs(x1 - x0) + 2, 2}, kLine); };
    auto vline = [&](float x, float y0, float y1) { fill({x - 1, std::min(y0, y1), 2, std::abs(y1 - y0)}, kLine); };
    auto mid = [&](size_t n) { return box(n).x + box(n).w / 2; };
    auto foot = [&](size_t n) { return box(n).y + box(n).h; };
    // Two Sims joined by a bar under their feet; where the bar's middle is.
    auto bracket = [&](size_t a, size_t b) {
        const float bar = std::max(foot(a), foot(b)) + kDrop;
        vline(mid(a), foot(a), bar);
        vline(mid(b), foot(b), bar);
        hline(mid(a), mid(b), bar);
        return std::pair{(mid(a) + mid(b)) / 2, bar};
    };
    for (const auto& brood : m_layout.broods) {
        if (brood.parents.empty() || brood.children.empty()) continue;
        const auto [px, py] = brood.parents.size() >= 2 ? bracket(brood.parents.front(), brood.parents.back())
                                                        : std::pair{mid(brood.parents.front()), foot(brood.parents.front())};
        // Down from the parents to a bar over the children, then down into each.
        float top = box(brood.children.front()).y;
        for (size_t c : brood.children) top = std::min(top, box(c).y);
        const float over = std::max(py + kDrop / 2, top - kDrop);
        float left = px, right = px;
        for (size_t c : brood.children) {
            left = std::min(left, mid(c));
            right = std::max(right, mid(c));
            vline(mid(c), over, box(c).y);
        }
        vline(px, py, over);
        hline(left, right, over);
    }
    for (const auto& [a, b] : m_layout.couples) bracket(a, b);

    const gfx::Texture* backdrop = ui_texture(kBackdrop);
    const gfx::Texture* frame = ui_texture(kFrame);
    for (size_t i = 0; i < m_placed.size(); ++i) {
        const gfx::FRect& r = m_placed[i].box;
        const auto& n = m_layout.nodes[m_placed[i].node];
        if (backdrop) blit(*backdrop, {0, 0, static_cast<float>(backdrop->width()), static_cast<float>(backdrop->height())}, r);
        else fill(r, {112, 136, 120, 255});
        // The head shot inside the frame's edge.
        const float inset = std::round(r.w * 0.08f);
        if (const gfx::Texture* f = face(n.id)) {
            blit(*f, {0, 0, static_cast<float>(f->width()), static_cast<float>(f->height())},
                {r.x + inset, r.y + inset, r.w - 2 * inset, r.h - 2 * inset});
        }
        if (frame) {
            // Picked: green; under the mouse: the light frame; else the plain one.
            const int state = n.focus || (static_cast<int>(i) == m_pressed && m_pressed == m_hover) ? 2 : static_cast<int>(i) == m_hover ? 3 : 1;
            const float fw = static_cast<float>(frame->width()) / 4, fh = static_cast<float>(frame->height());
            blit(*frame, {fw * static_cast<float>(state), 0, fw, fh}, r);
        }
        if (n.more) {
            // "...": three dots under the right edge.
            for (int d = 0; d < 3; ++d) fill({r.x + r.w - 10 + static_cast<float>(d) * 4, r.y + r.h + 3, 2, 2}, kDots);
        }
    }
}

int FamilyTreePopup::node_at(float x, float y) const
{
    if (x < m_clip.x || y < m_clip.y || x >= m_clip.x + m_clip.w || y >= m_clip.y + m_clip.h) return -1;
    for (size_t i = 0; i < m_placed.size(); ++i) {
        const gfx::FRect& r = m_placed[i].box;
        if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) return static_cast<int>(i);
    }
    return -1;
}

void FamilyTreePopup::mouse_move(float x, float y)
{
    if (!m_open) return;
    m_view->on_mouse_move(x, y);
    m_hover = node_at(x, y);
}

void FamilyTreePopup::mouse_down(float x, float y)
{
    if (!m_open) return;
    m_pressed = node_at(x, y);
    if (m_pressed < 0) m_view->on_mouse_down(x, y);
}

void FamilyTreePopup::mouse_up(float x, float y)
{
    if (!m_open) return;
    const int pressed = std::exchange(m_pressed, -1);
    if (pressed >= 0) {
        // A click on a Sim: the tree around them.
        if (node_at(x, y) == pressed && static_cast<size_t>(pressed) < m_placed.size()) {
            const auto& n = m_layout.nodes[m_placed[static_cast<size_t>(pressed)].node];
            if (m_sound) m_sound(ui::View::kDefaultClickSound);
            if (!n.focus) refocus(n.id);
        }
        return;
    }
    if (m_view->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_view->clicked(); b && b->id == kOk) close();
    }
}

std::string FamilyTreePopup::tooltip() const
{
    if (!m_open) return {};
    if (m_hover >= 0 && static_cast<size_t>(m_hover) < m_placed.size() && m_name) {
        if (const FamilyGraph::Sim* s = m_graph.sim(m_layout.nodes[m_placed[static_cast<size_t>(m_hover)].node].id)) return m_name(s->character);
    }
    if (const ui::Element* e = m_view->hovered()) return std::string(e->get("tiptext").value_or(""));
    return {};
}

} // namespace genie
