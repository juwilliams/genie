// Decorating the neighborhood: the puck's Decorations panel.
//
// A decoration picked from the catalog rides under the mouse out over the
// neighborhood, standing on the ground (or the water, for boats and swans),
// lit up where it can go and tinted red where it can't: not off the map,
// not on a road or a lot unless the catalog allows it, and on land or water
// as the catalog says. A click puts it down; , and . turn it. The Hand
// picks up a decoration already there to move it, and Delete takes away the
// one held; the Eyedropper picks up the kind of the one clicked, to put more
// of them down. Each change can be undone and redone.
//
// Like a new lot, the changes are kept for the session (and for the
// neighborhood when it is opened again), not written to its files: they are
// a list of edits played over the neighborhood's own decorations.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

constexpr float kPi = 3.14159265f;

gfx::Mat4 decoration_world(float x, float y, float z, float rotation_deg)
{
    return gfx::Mat4::game_to_view() * gfx::Mat4::translation(x, y, z) * gfx::Mat4::rotation_z(rotation_deg * kPi / 180.0f);
}

} // namespace

const DecorationItem* NeighborhoodView::deco_item(uint32_t guid)
{
    if (m_deco_items.empty()) m_deco_items = load_decoration_catalog(m_resources, 1, true);
    for (const DecorationItem& item : m_deco_items) {
        if (item.guid == guid) return &item;
    }
    return nullptr;
}

void NeighborhoodView::set_decoration_tool(DecorationTool tool, uint32_t guid)
{
    // A decoration picked up with the hand goes back where it was.
    if (m_deco_moving < m_hood_decos.size()) {
        HoodDecoration& d = m_hood_decos[m_deco_moving];
        if (d.instance < m_instances.size()) m_instances[d.instance].visible = !d.removed;
        m_deco_moving = SIZE_MAX;
    }
    if (tool == DecorationTool::Place && !deco_item(guid)) tool = DecorationTool::None;
    if (tool != DecorationTool::Place || guid != m_deco_guid) m_deco_rotation = 0;
    m_deco_tool = tool;
    m_deco_guid = tool == DecorationTool::Place ? guid : 0;
    set_decoration_hover(SIZE_MAX);
    m_deco_ghost.clear();
    update_decoration_spot();
}

uint32_t NeighborhoodView::decoration_held() const
{
    if (m_deco_tool == DecorationTool::Place) return m_deco_guid;
    if (m_deco_moving < m_hood_decos.size()) return m_hood_decos[m_deco_moving].guid;
    return 0;
}

void NeighborhoodView::set_decoration_hidden(bool hidden)
{
    if (hidden == m_deco_hidden) return;
    m_deco_hidden = hidden;
    update_decoration_spot();
}

bool NeighborhoodView::on_lot_footprint(float x, float y) const
{
    for (const LotRecord& lot : m_lots) {
        if (x >= lot.x0 && x <= lot.x1 && y >= lot.y0 && y <= lot.y1) return true;
    }
    return false;
}

void NeighborhoodView::set_decoration_hover(size_t index)
{
    if (index == m_deco_hover) return;
    if (m_deco_hover < m_hood_decos.size()) {
        const size_t inst = m_hood_decos[m_deco_hover].instance;
        if (inst < m_instances.size()) m_instances[inst].highlight = 0;
    }
    m_deco_hover = index;
    if (m_deco_hover < m_hood_decos.size()) {
        const size_t inst = m_hood_decos[m_deco_hover].instance;
        if (inst < m_instances.size()) m_instances[inst].highlight = 0.6f;
    }
}

// The decoration drawn under the mouse (in the view's 0..1 coordinates):
// the nearest whose upright (from its foot to the top of its model) passes
// close to the mouse on the screen.
size_t NeighborhoodView::decoration_at(float nx, float ny) const
{
    const gfx::Mat4 vp = m_inverse_vp.inverse();
    const float mx = nx * 2 - 1, my = 1 - ny * 2;
    const gfx::Mat4 to_view = gfx::Mat4::game_to_view();
    size_t best = SIZE_MAX;
    float best_d = 1e9f;
    for (size_t i = 0; i < m_hood_decos.size(); ++i) {
        const HoodDecoration& d = m_hood_decos[i];
        if (d.removed || d.instance >= m_instances.size() || !m_instances[d.instance].visible) continue;
        float height = 4, radius = 2;
        if (auto b = m_model_bounds.find(m_instances[d.instance].model); b != m_model_bounds.end()) {
            height = std::max(1.0f, b->second[5]);
            radius = std::max({1.0f, std::fabs(b->second[0]), std::fabs(b->second[1]), std::fabs(b->second[3]), std::fabs(b->second[4])});
        }
        const gfx::Vec3 foot = vp.project(to_view.project({d.x, d.y, d.z}));
        const gfx::Vec3 top = vp.project(to_view.project({d.x, d.y, d.z + height}));
        const gfx::Vec3 side = vp.project(to_view.project({d.x + radius, d.y, d.z + height / 2}));
        const gfx::Vec3 mid{(foot.x + top.x) / 2, (foot.y + top.y) / 2, 0};
        if (foot.z < -1 || foot.z > 1) continue; // behind the camera
        // Distance from the mouse to the segment foot-top, against the
        // model's width on the screen.
        const float sx = top.x - foot.x, sy = top.y - foot.y;
        const float len2 = sx * sx + sy * sy;
        float t = len2 > 0 ? ((mx - foot.x) * sx + (my - foot.y) * sy) / len2 : 0;
        t = std::clamp(t, 0.0f, 1.0f);
        const float dx = mx - (foot.x + sx * t), dy = my - (foot.y + sy * t);
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float width = std::max(0.012f, std::hypot(side.x - mid.x, side.y - mid.y));
        if (dist > width) continue;
        const float score = dist / width;
        if (score < best_d) best_d = score, best = i;
    }
    return best;
}

void NeighborhoodView::update_decoration_spot()
{
    m_deco_ghost.clear();
    m_deco_spot = m_deco_ok = false;
    if (m_deco_tool == DecorationTool::None || m_selected >= 0) {
        set_decoration_hover(SIZE_MAX);
        return;
    }
    const float nx = m_deco_mouse.first, ny = m_deco_mouse.second;
    if (m_deco_hidden || nx < 0 || ny < 0) {
        set_decoration_hover(SIZE_MAX);
        return;
    }
    // The hand and eyedropper show what they'd pick up.
    const bool moving = m_deco_moving < m_hood_decos.size();
    if (m_deco_tool != DecorationTool::Place && !moving) {
        set_decoration_hover(decoration_at(nx, ny));
        // An effect has no model of its own where it plays: its marker shows
        // what the hand or eyedropper is over.
        if (m_deco_hover < m_hood_decos.size()) {
            const HoodDecoration& d = m_hood_decos[m_deco_hover];
            if (const DecorationItem* item = deco_item(d.guid)) {
                const int marker = decoration_ghost_model(item->model + "_cres");
                if (marker >= 0 && d.instance < m_instances.size() && marker != m_instances[d.instance].model) {
                    gfx::ModelInstance ghost;
                    ghost.model = marker;
                    ghost.world = decoration_world(d.x, d.y, d.z, d.rotation);
                    ghost.highlight = 0.6f;
                    m_deco_ghost.push_back(ghost);
                }
            }
        }
        return;
    }
    set_decoration_hover(SIZE_MAX);
    const uint32_t guid = moving ? m_hood_decos[m_deco_moving].guid : m_deco_guid;
    const DecorationItem* item = deco_item(guid);
    if (!item) return;
    float gx = 0, gy = 0;
    if (!ground_under(nx, ny, gx, gy)) return;
    m_deco_spot = true;
    m_deco_x = gx;
    m_deco_y = gy;
    m_deco_ok = decoration_spot_problem(*item, m_site_map, gx, gy, on_lot_footprint(gx, gy)) == DecorationProblem::None;
    const int model = decoration_ghost_model(item->model + "_cres");
    if (model < 0) return;
    float z = ground_height(m_site_map, gx, gy);
    if (item->surface == 1) z = std::max(z, m_site_map.sea_level);
    gfx::ModelInstance ghost;
    ghost.model = model;
    ghost.world = decoration_world(gx, gy, z, m_deco_rotation);
    ghost.highlight = m_deco_ok ? 0.35f : -1.0f; // red where it can't go
    m_deco_ghost.push_back(ghost);
}

void NeighborhoodView::apply_decoration_edit(const DecorationEdit& e, bool forward)
{
    while (m_hood_decos.size() <= e.index) {
        HoodDecoration none;
        none.removed = true;
        m_hood_decos.push_back(none);
    }
    HoodDecoration& d = m_hood_decos[e.index];
    const size_t instance = d.instance;
    switch (e.kind) {
    case DecorationEdit::Add: d = e.after; d.removed = !forward; break;
    case DecorationEdit::Remove: d = e.before; d.removed = forward; break;
    case DecorationEdit::Move: d = forward ? e.after : e.before; d.removed = false; break;
    }
    d.instance = instance;
    // Its model in the scene, made the first time it's shown.
    if (d.instance >= m_instances.size() && !d.removed) {
        const DecorationItem* item = deco_item(d.guid);
        const int model = item ? decoration_model(item->model + "_cres") : -1;
        if (model >= 0) {
            m_instances.push_back({model, decoration_world(d.x, d.y, d.z, d.rotation)});
            d.instance = m_instances.size() - 1;
        }
    }
    if (d.instance < m_instances.size()) {
        m_instances[d.instance].world = decoration_world(d.x, d.y, d.z, d.rotation);
        m_instances[d.instance].visible = !d.removed;
        m_instances[d.instance].highlight = 0;
    }
}

void NeighborhoodView::do_decoration_edit(DecorationEdit e)
{
    apply_decoration_edit(e, true);
    m_deco_edits[m_hood_folder].push_back(std::move(e));
    m_deco_undone[m_hood_folder].clear();
}

bool NeighborhoodView::can_undo_decoration() const
{
    auto it = m_deco_edits.find(m_hood_folder);
    return it != m_deco_edits.end() && !it->second.empty();
}

bool NeighborhoodView::can_redo_decoration() const
{
    auto it = m_deco_undone.find(m_hood_folder);
    return it != m_deco_undone.end() && !it->second.empty();
}

bool NeighborhoodView::undo_decoration()
{
    if (!can_undo_decoration()) return false;
    set_decoration_tool(m_deco_tool, m_deco_guid); // puts down what the hand holds
    auto& done = m_deco_edits[m_hood_folder];
    DecorationEdit e = std::move(done.back());
    done.pop_back();
    apply_decoration_edit(e, false);
    m_deco_undone[m_hood_folder].push_back(std::move(e));
    update_decoration_spot();
    return true;
}

bool NeighborhoodView::redo_decoration()
{
    if (!can_redo_decoration()) return false;
    set_decoration_tool(m_deco_tool, m_deco_guid);
    auto& undone = m_deco_undone[m_hood_folder];
    DecorationEdit e = std::move(undone.back());
    undone.pop_back();
    apply_decoration_edit(e, true);
    m_deco_edits[m_hood_folder].push_back(std::move(e));
    update_decoration_spot();
    return true;
}

void NeighborhoodView::restore_decoration_edits()
{
    m_deco_tool = DecorationTool::None;
    m_deco_guid = 0;
    m_deco_moving = m_deco_hover = SIZE_MAX;
    m_deco_ghost.clear();
    auto it = m_deco_edits.find(m_hood_folder);
    if (it == m_deco_edits.end()) return;
    for (const DecorationEdit& e : it->second) apply_decoration_edit(e, true);
    if (!it->second.empty()) log::info("{} decoration changes made earlier this session", it->second.size());
}

void NeighborhoodView::decoration_click()
{
    using T = DecorationTool;
    const bool moving = m_deco_moving < m_hood_decos.size();
    if (m_deco_tool == T::Place || moving) {
        update_decoration_spot();
        const uint32_t guid = moving ? m_hood_decos[m_deco_moving].guid : m_deco_guid;
        const DecorationItem* item = deco_item(guid);
        if (!m_deco_spot || !item) return;
        if (!m_deco_ok) {
            const DecorationProblem p = decoration_spot_problem(*item, m_site_map, m_deco_x, m_deco_y, on_lot_footprint(m_deco_x, m_deco_y));
            const char* why = p == DecorationProblem::OnRoad   ? "on a road"
                            : p == DecorationProblem::OnLot    ? "on a lot"
                            : p == DecorationProblem::NeedsLand ? "in the water"
                            : p == DecorationProblem::NeedsWater ? "on land"
                                                                 : "off the neighborhood";
            log::info("{} can't go {}", item->name, why);
            return;
        }
        HoodDecoration d;
        d.guid = guid;
        d.x = m_deco_x;
        d.y = m_deco_y;
        d.z = ground_height(m_site_map, m_deco_x, m_deco_y);
        if (item->surface == 1) d.z = std::max(d.z, m_site_map.sea_level);
        d.rotation = m_deco_rotation;
        DecorationEdit e;
        if (moving) {
            e.kind = DecorationEdit::Move;
            e.index = m_deco_moving;
            e.before = m_hood_decos[m_deco_moving];
            e.after = d;
            m_deco_moving = SIZE_MAX;
        } else {
            e.kind = DecorationEdit::Add;
            e.index = m_hood_decos.size();
            e.after = d;
        }
        do_decoration_edit(e);
        log::info("{} {} at {:.0f}, {:.0f}", item->name, moving ? "moved" : "put down", d.x, d.y);
        update_decoration_spot();
        return;
    }
    const size_t at = decoration_at(m_deco_mouse.first, m_deco_mouse.second);
    if (at >= m_hood_decos.size()) return;
    if (m_deco_tool == T::Eyedropper) {
        // More of the same kind, turned the same way.
        const float rotation = m_hood_decos[at].rotation;
        set_decoration_tool(T::Place, m_hood_decos[at].guid);
        m_deco_rotation = rotation;
        update_decoration_spot();
        return;
    }
    // The hand picks it up; it follows the mouse until put down.
    set_decoration_hover(SIZE_MAX);
    m_deco_moving = at;
    m_deco_rotation = m_hood_decos[at].rotation;
    if (m_hood_decos[at].instance < m_instances.size()) m_instances[m_hood_decos[at].instance].visible = false;
    update_decoration_spot();
}

bool NeighborhoodView::decoration_event(const SDL_Event& ev)
{
    if (m_deco_tool == DecorationTool::None || m_selected >= 0) return false;
    const bool holding = m_deco_tool == DecorationTool::Place || m_deco_moving < m_hood_decos.size();
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (SDL_Window* win = SDL_GetWindowFromID(ev.motion.windowID)) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(win, &ww, &wh);
            if (ww > 0 && wh > 0) {
                m_deco_mouse = {ev.motion.x / ww, ev.motion.y / wh};
                update_decoration_spot();
            }
        }
        return false; // a drag still turns the view
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ev.button.button != SDL_BUTTON_LEFT || m_drag >= 5) return false;
        m_rotating = false;
        decoration_click();
        return true;
    case SDL_EVENT_KEY_DOWN:
        // , and . turn what's held, an eighth of a turn at a time.
        if (holding && (ev.key.key == SDLK_COMMA || ev.key.key == SDLK_PERIOD)) {
            m_deco_rotation = std::fmod(m_deco_rotation + (ev.key.key == SDLK_PERIOD ? 45.0f : -45.0f) + 360.0f, 360.0f);
            update_decoration_spot();
            return true;
        }
        // Delete (or Backspace) takes away the decoration the hand holds.
        if ((ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) && m_deco_moving < m_hood_decos.size()) {
            DecorationEdit e;
            e.kind = DecorationEdit::Remove;
            e.index = m_deco_moving;
            e.before = m_hood_decos[m_deco_moving];
            m_deco_moving = SIZE_MAX;
            do_decoration_edit(e);
            if (const DecorationItem* item = deco_item(e.before.guid)) log::info("{} taken away", item->name);
            update_decoration_spot();
            return true;
        }
        return false;
    default: return false;
    }
}

} // namespace genie
