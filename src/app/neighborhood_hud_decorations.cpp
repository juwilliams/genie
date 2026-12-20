// The neighborhood puck's Decorations panel, as the game lays it out
// (0x4D517180): the Hand and Eyedropper with Undo and Redo on the left, the
// catalog's groups (Flora, Stone, Landmarks, Effects, Miscellaneous) in the
// middle, and the catalog itself on the right, a page of pictures at a time,
// two rows deep or, expanded, four. A picture picked is carried out over the
// neighborhood to be put down; the view does the rest (hood_decorations.cpp).

#include "app/neighborhood_hud.h"

#include "content/image.h"
#include "core/log.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

constexpr uint32_t kHand = 0x000000A5, kEyedropper = 0x000000A4, kUndo = 0x000000A1, kRedo = 0x000000A2;
constexpr uint32_t kCollapsed = 0x00001000, kExpanded = 0x00002000;
constexpr uint32_t kExpand = 0x00001009, kCollapse = 0x00002009;
constexpr uint32_t kCustomCollapsed = 0x0000100A, kCustomExpanded = 0x0000200A; // Delete Custom Content
constexpr uint32_t kUiImages = 0x499DB772; // the game's pictures in ui.package
constexpr int kColumns = 3;

// The groups' buttons and the catalog's names for them.
constexpr std::pair<uint32_t, const char*> kSorts[] = {
    {0x0000A100, "flora"}, {0x0000A200, "stone"}, {0x0000A300, "landmark"}, {0x0000A400, "effects"}, {0x0000A500, "misc"},
};

void set_shown(ui::Element* e, bool shown)
{
    if (e) e->set("winflag_visible", shown ? "yes" : "no");
}

void set_enabled(ui::Element* e, bool enabled)
{
    if (e) e->set("winflag_enabled", enabled ? "yes" : "no");
}

// Where an element is in its layout (the root's top left at 0, 0).
ui::Rect in_layout(const ui::Element* e)
{
    ui::Rect r = e->area;
    for (const ui::Element* p = e->parent; p && p->parent; p = p->parent) {
        r.x += p->area.x;
        r.y += p->area.y;
    }
    return r;
}

} // namespace

void NeighborhoodHud::set_decoration_state(DecorationTool tool, uint32_t held, bool can_undo, bool can_redo)
{
    m_deco_tool = tool;
    m_deco_held = held;
    m_deco_can_undo = can_undo;
    m_deco_can_redo = can_redo;
}

void NeighborhoodHud::show_decoration_sort(const std::string& sort)
{
    if (!m_deco_loaded) {
        m_deco_items = load_decoration_catalog(m_resources, m_language);
        m_deco_loaded = true;
        log::info("Decorations catalog: {} decorations", m_deco_items.size());
    }
    m_deco_sort = sort;
    m_deco_shown.clear();
    for (size_t i = 0; i < m_deco_items.size(); ++i) {
        if (m_deco_items[i].sort == sort) m_deco_shown.push_back(i);
    }
    m_deco_page = 0;
    m_deco_hover.reset();
}

int NeighborhoodHud::decoration_pages() const
{
    const int per_page = kColumns * (m_deco_expanded ? 4 : 2);
    return std::max(1, static_cast<int>((m_deco_shown.size() + per_page - 1) / per_page));
}

void NeighborhoodHud::prepare_decorations()
{
    if (!m_deco_loaded) show_decoration_sort(m_deco_sort);
    ui::View& v = *m_decorations.view;
    set_shown(v.find(kCollapsed), !m_deco_expanded);
    set_shown(v.find(kExpanded), m_deco_expanded);
    // Custom content isn't read, so there's none to delete.
    set_shown(v.find(kCustomCollapsed), false);
    set_shown(v.find(kCustomExpanded), false);
    for (auto [id, sort] : kSorts) v.set_latched(v.find(id), m_deco_sort == sort);
    v.set_latched(v.find(kHand), m_deco_tool == DecorationTool::Hand);
    v.set_latched(v.find(kEyedropper), m_deco_tool == DecorationTool::Eyedropper);
    set_enabled(v.find(kUndo), m_deco_can_undo);
    set_enabled(v.find(kRedo), m_deco_can_redo);
    m_deco_page = std::clamp(m_deco_page, 0, decoration_pages() - 1);
    for (uint32_t id : {0x00001004u, 0x00002004u}) set_enabled(v.find(id), m_deco_page > 0);
    for (uint32_t id : {0x00001005u, 0x00002005u}) set_enabled(v.find(id), m_deco_page + 1 < decoration_pages());
}

const gfx::Texture* NeighborhoodHud::decoration_thumbnail(const DecorationItem& item, int& budget)
{
    if (auto it = m_deco_thumbs.find(item.guid); it != m_deco_thumbs.end()) return it->second.get();
    if (m_deco_thumbs_failed.contains(item.guid) || budget <= 0) return nullptr;
    --budget;
    // The game's own picture (the effects have one), else one drawn of its model.
    if (item.thumbnail != 0) {
        std::string error;
        auto data = m_resources.read(ResourceKey{type_ids::Image, kUiImages, item.thumbnail, 0}, error);
        auto img = data ? decode_image(*data, error) : std::nullopt;
        if (img) return (m_deco_thumbs[item.guid] = m_renderer->create_texture(img->width, img->height, img->rgba.data())).get();
    }
    constexpr int kSize = 64;
    std::vector<uint8_t> rgba;
    if (!m_deco_thumbnailer || !m_deco_thumbnailer(item, kSize, rgba)) {
        m_deco_thumbs_failed.insert(item.guid);
        return nullptr;
    }
    return (m_deco_thumbs[item.guid] = m_renderer->create_texture(kSize, kSize, rgba.data())).get();
}

void NeighborhoodHud::draw_decorations()
{
    ui::View& v = *m_decorations.view;
    const ui::Element* grid = v.find(m_deco_expanded ? 0x00002006 : 0x00001006);
    const ui::Element* bar = v.find(m_deco_expanded ? 0x00002008 : 0x00001008);
    m_deco_cells.clear();
    if (!grid) return;
    const ui::Rect g = in_layout(grid);
    const int rows = m_deco_expanded ? 4 : 2;
    const float cw = g.w / kColumns, ch = g.h / rows;
    const float side = std::min(cw, ch) - 2;
    const float gx = m_decorations.x + g.x, gy = m_decorations.y + g.y;
    const size_t per_page = static_cast<size_t>(kColumns * rows);
    const size_t first = static_cast<size_t>(m_deco_page) * per_page;
    int budget = 4; // pictures drawn a frame, so opening a group doesn't stall
    for (size_t k = 0; k < per_page && first + k < m_deco_shown.size(); ++k) {
        const size_t index = m_deco_shown[first + k];
        const DecorationItem& item = m_deco_items[index];
        const int col = static_cast<int>(k) % kColumns, row = static_cast<int>(k) / kColumns;
        const gfx::FRect box{std::floor(gx + col * cw + (cw - side) / 2), std::floor(gy + row * ch + (ch - side) / 2), side, side};
        m_deco_cells.push_back({box, index});
        const bool hover = m_deco_hover && *m_deco_hover == index;
        const bool picked = m_deco_tool == DecorationTool::Place && m_deco_held == item.guid;
        if (picked) m_renderer->fill_rect(box, {255, 236, 140, 150});
        else if (hover) m_renderer->fill_rect(box, {255, 255, 255, 90});
        if (const gfx::Texture* t = decoration_thumbnail(item, budget)) {
            m_renderer->draw(*t, nullptr, box);
        } else if (m_font && m_deco_thumbs_failed.contains(item.guid)) {
            // No picture: its name, small.
            m_font->draw(item.name, box.x + 2, box.y + box.h / 2 - 5, 9.0f, {20, 20, 60, 255});
        }
        if (hover || picked) {
            const gfx::Color c = picked ? gfx::Color{240, 200, 40, 255} : gfx::Color{255, 255, 255, 220};
            m_renderer->fill_rect({box.x - 1, box.y - 1, box.w + 2, 2}, c);
            m_renderer->fill_rect({box.x - 1, box.y + box.h - 1, box.w + 2, 2}, c);
            m_renderer->fill_rect({box.x - 1, box.y, 2, box.h}, c);
            m_renderer->fill_rect({box.x + box.w - 1, box.y, 2, box.h}, c);
        }
    }
    // Which page: the scroll bar's thumb.
    const int pages = decoration_pages();
    if (bar && pages > 1) {
        const ui::Rect b = in_layout(bar);
        const float bw = b.w / static_cast<float>(pages);
        m_renderer->fill_rect({m_decorations.x + b.x + bw * static_cast<float>(m_deco_page) + 1, m_decorations.y + b.y + 3, bw - 2, b.h - 6},
            {70, 90, 170, 200});
    }
}

void NeighborhoodHud::decorations_hover(float x, float y)
{
    m_deco_hover.reset();
    for (const DecoCell& c : m_deco_cells) {
        if (x >= c.box.x && y >= c.box.y && x < c.box.x + c.box.w && y < c.box.y + c.box.h) m_deco_hover = c.item;
    }
}

std::string NeighborhoodHud::decoration_tip() const
{
    if (!m_deco_hover || *m_deco_hover >= m_deco_items.size()) return {};
    const DecorationItem& item = m_deco_items[*m_deco_hover];
    return item.description.empty() ? item.name : item.name + ": " + item.description;
}

void NeighborhoodHud::pick_decoration_tool(DecorationTool tool, uint32_t guid)
{
    // Picking what's already in hand puts it back.
    if (tool == m_deco_tool && (tool != DecorationTool::Place || guid == m_deco_held)) {
        tool = DecorationTool::None;
        guid = 0;
    }
    m_deco_requests.push_back({DecorationRequest::Tool, tool, guid});
    // Shown straight away; the view's state follows next frame.
    m_deco_tool = tool;
    m_deco_held = guid;
}

bool NeighborhoodHud::decorations_mouse_up(float x, float y)
{
    ui::View& v = *m_decorations.view;
    const bool button = v.on_mouse_up(x, y).has_value();
    for (const DecoCell& c : m_deco_cells) {
        if (x >= c.box.x && y >= c.box.y && x < c.box.x + c.box.w && y < c.box.y + c.box.h) {
            pick_decoration_tool(DecorationTool::Place, m_deco_items[c.item].guid);
            if (m_sound) m_sound(ui::View::kDefaultClickSound);
            return true;
        }
    }
    const ui::Element* b = button ? v.clicked() : nullptr;
    if (!b) return false;
    for (auto [id, sort] : kSorts) {
        if (b->id == id) {
            show_decoration_sort(sort);
            return true;
        }
    }
    switch (b->id) {
    case kExpand: m_deco_expanded = true; break;
    case kCollapse: m_deco_expanded = false; break;
    case 0x00001004:
    case 0x00002004: --m_deco_page; break;
    case 0x00001005:
    case 0x00002005: ++m_deco_page; break;
    case kHand: pick_decoration_tool(DecorationTool::Hand); break;
    case kEyedropper: pick_decoration_tool(DecorationTool::Eyedropper); break;
    case kUndo: m_deco_requests.push_back({DecorationRequest::Undo}); break;
    case kRedo: m_deco_requests.push_back({DecorationRequest::Redo}); break;
    default: log::info("{} isn't available yet", b->get("tiptext").value_or("That button")); break;
    }
    return true;
}

bool NeighborhoodHud::decoration_key(int keycode)
{
    if (m_panel != Panel::Decorations) return false;
    const bool ctrl = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
    switch (keycode) {
    case SDLK_H: pick_decoration_tool(DecorationTool::Hand); return true;
    case SDLK_E: pick_decoration_tool(DecorationTool::Eyedropper); return true;
    case SDLK_Z:
        if (!ctrl) return false;
        m_deco_requests.push_back({DecorationRequest::Undo});
        return true;
    case SDLK_Y:
        if (!ctrl) return false;
        m_deco_requests.push_back({DecorationRequest::Redo});
        return true;
    default: return false;
    }
}

} // namespace genie
