// Which of the game's cursors to show over the neighborhood and the open lot:
// the camera's drags and edge scrolling, then Buy and Build mode's tools, then
// in live mode what a click on the Sim, object or floor under the mouse would do.

#include "app/neighborhood_view.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace genie {

CursorKind NeighborhoodView::cursor_kind(float nx, float ny, bool over_panel)
{
    // The camera's drags.
    if (m_panning) return CursorKind::Pan;
    if (m_orbiting || (m_rotating && m_drag >= 5 && m_selected < 0)) return CursorKind::RotateView;
    if (m_lot_intro || m_pie) return CursorKind::Arrow;

    // The window's edge scrolls the view; the arrows say which way.
    SDL_Window* focus = SDL_GetMouseFocus();
    if (focus && focus == SDL_GetKeyboardFocus() && !m_rotating) {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(focus, &ww, &wh);
        constexpr float kEdge = 3;
        const float mx = nx * static_cast<float>(ww), my = ny * static_cast<float>(wh);
        if (ww > 0 && wh > 0) {
            const int h = mx <= kEdge ? -1 : mx >= static_cast<float>(ww) - 1 - kEdge ? 1 : 0;
            const int v = my <= kEdge ? -1 : my >= static_cast<float>(wh) - 1 - kEdge ? 1 : 0;
            if (v < 0) return h < 0 ? CursorKind::ScrollUpLeft : h > 0 ? CursorKind::ScrollUpRight : CursorKind::ScrollUp;
            if (v > 0) return h < 0 ? CursorKind::ScrollDownLeft : h > 0 ? CursorKind::ScrollDownRight : CursorKind::ScrollDown;
            if (h != 0) return h < 0 ? CursorKind::ScrollLeft : CursorKind::ScrollRight;
        }
    }
    if (over_panel || m_selected < 0) return CursorKind::Arrow;

    // Buy mode: the open hand over what can be picked up, the closed hand
    // (green or red) holding something, and the turning arrows while turning it.
    if (m_buy_mode) {
        if (m_buy_held) {
            if (m_buy_rotating) return CursorKind::RotateObject;
            return m_buy_held->on_lot && m_buy_held->valid ? CursorKind::HoldValid : CursorKind::HoldInvalid;
        }
        return m_buy_hover >= 0 ? CursorKind::Hand : CursorKind::Arrow;
    }

    // Build mode: the design tool, or the sledgehammer taking walls down.
    if (m_build_mode) {
        if (m_build_tool.kind == BuildTool::Kind::None) return CursorKind::Arrow;
        const bool wall_tool = m_build_tool.kind == BuildTool::Kind::Wall || m_build_tool.kind == BuildTool::Kind::Room ||
                               m_build_tool.kind == BuildTool::Kind::Fence;
        const bool erasing = m_build_dragging ? m_build_erasing : (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
        if (wall_tool && erasing) return CursorKind::Bulldoze;
        return CursorKind::DesignTool;
    }

    // Live mode.
    if (const int sim = walker_at(nx, ny); sim >= 0) {
        const Walker& w = m_walkers[static_cast<size_t>(sim)];
        // The family's other Sims are picked with a click; anyone else (and
        // the picked Sim itself) is someone to do something with.
        if (w.household && sim != m_selected_sim) return CursorKind::SelectSim;
        return CursorKind::LivePerson;
    }
    if (m_selected_sim < 0) return CursorKind::LiveNothing;

    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    if (const int object = pick_object(a, b); object >= 0) {
        if (object != m_cursor_object) {
            m_cursor_object = object;
            m_cursor_object_has_menu = false;
            const auto list = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
            if (list != m_lot_pickables.end() && static_cast<size_t>(object) < list->second.size()) {
                const Walker& me = m_walkers[static_cast<size_t>(m_selected_sim)];
                const auto rig = m_animated_sims.find(me.model);
                const char age = rig == m_animated_sims.end() ? 'a' : rig->second.rig.age;
                m_cursor_object_has_menu =
                    !m_interactions.entries(list->second[static_cast<size_t>(object)].resource, age == 't' || age == 'a' || age == 'e').empty();
            }
        }
        return m_cursor_object_has_menu ? CursorKind::LiveObjectAvail : CursorKind::LiveObjectUnavail;
    }
    m_cursor_object = -1;

    // The floor: somewhere the picked Sim can walk to, on the floors shown.
    if (std::abs(b.z - a.z) < 1e-6f || m_walk_map.levels() == 0) return CursorKind::LiveNothing;
    for (int level = std::min(m_walk_map.levels() - 1, m_view_level); level >= m_walk_map.ground_level(); --level) {
        float px = (a.x + b.x) / 2, py = (a.y + b.y) / 2, t = -1;
        for (int k = 0; k < 3; ++k) {
            const float z = m_walk_map.floor_height(level, px, py);
            t = (z - a.z) / (b.z - a.z);
            px = a.x + (b.x - a.x) * t;
            py = a.y + (b.y - a.y) * t;
        }
        if (t < 0 || t > 1 || px < 0 || py < 0 || px >= static_cast<float>(m_walk_map.width()) || py >= static_cast<float>(m_walk_map.height()))
            continue;
        if (m_walk_map.walkable(level, static_cast<int>(px), static_cast<int>(py))) return CursorKind::WalkHere;
    }
    return CursorKind::LiveNothing;
}

} // namespace genie
