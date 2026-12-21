// Build mode on an open lot: the Wall and Room tools, floor coverings and
// wall coverings, as the game's Build mode has them, with undo and redo.
//
// Each change is made on a copy of the lot's architecture (its wall graph,
// wall coverings, floor grid and the names the grids use), and the lot's
// floors, walls, roofs and walk map are rebuilt from it straight away.
// Changes last while genie runs: the lot file isn't written yet.

#include "app/neighborhood_view.h"

#include "content/lot_architecture.h"
#include "content/lot_openings.h"
#include "content/lot_terrain.h"
#include "core/log.h"

#include <cstring>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <set>

namespace genie {

namespace {

// Content levels at or above this aren't shown (sold, held, put away).
constexpr int kHiddenLevel = 1 << 20;

// The covering a catalog GUID stands for in the lot's grids ("6cc13e32").
std::string covering_value(uint32_t guid) { return std::format("{:x}", guid); }

std::string money(int64_t v)
{
    std::string digits = std::to_string(v < 0 ? -v : v);
    std::string out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return std::string(v < 0 ? "-" : "") + "\xC2\xA7" + out;
}

bool mouse_in_window(float& nx, float& ny)
{
    SDL_Window* win = SDL_GetMouseFocus();
    if (!win) return false;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    if (ww <= 0 || wh <= 0) return false;
    float mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    nx = mx / static_cast<float>(ww);
    ny = my / static_cast<float>(wh);
    return true;
}

// An architecture holding only the parts of a preview: the lot's ground and
// levels, nothing built on them.
LotArchitecture bare_copy(const LotArchitecture& arch)
{
    LotArchitecture out;
    out.elevation = arch.elevation;
    out.base_floor = arch.base_floor;
    out.floor_patterns = arch.floor_patterns;
    std::fill(out.floor_patterns.data.begin(), out.floor_patterns.data.end(), uint8_t{0});
    out.wall_graph.base_floor = arch.wall_graph.base_floor;
    out.wall_graph.width = arch.wall_graph.width;
    out.wall_graph.height = arch.wall_graph.height;
    out.wall_graph.floors = arch.wall_graph.floors;
    return out;
}

// A flat-coloured, see-through, unlit model (the grid, the cursor): `rgb`
// as shown, `alpha` its opacity.
Model color_model(const char* name, std::vector<float> vertices, std::vector<uint32_t> indices, const float rgb[3], float alpha, int depth_bias)
{
    Model model;
    model.name = name;
    ModelMesh mesh;
    mesh.material.lighting = false;
    mesh.material.blend = ModelMaterial::Blend::Alpha;
    mesh.material.alpha_multiplier = alpha;
    mesh.material.depth_bias = depth_bias;
    // Untextured meshes are drawn 0.75 grey times the diffuse colour.
    for (int i = 0; i < 3; ++i) mesh.material.diffuse[i] = rgb[i] / 0.75f;
    mesh.vertices = std::move(vertices);
    mesh.indices = std::move(indices);
    model.meshes.push_back(std::move(mesh));
    return model;
}

// A quad from four points, facing up (or `n`).
void add_quad(std::vector<float>& v, std::vector<uint32_t>& idx, const gfx::Vec3 (&p)[4], gfx::Vec3 n = {0, 0, 1})
{
    const uint32_t base = static_cast<uint32_t>(v.size() / 8);
    for (const gfx::Vec3& q : p) v.insert(v.end(), {q.x, q.y, q.z, n.x, n.y, n.z, 0.0f, 0.0f});
    idx.insert(idx.end(), {base, base + 1, base + 2, base + 2, base + 3, base});
}

// The build grid: a thin line along each edge of the tiles that can be built
// on, lying on the level's floor height. Not where that height jumps (from a
// foundation's top up to the open level beside it): that's no floor to draw
// on; nor on the ground under a foundation or deck.
void grid_lines(const LotArchitecture& arch, int level, const lot_edit::BuildableTiles& tiles, std::vector<float>& v, std::vector<uint32_t>& idx)
{
    constexpr float kHalf = 0.018f, kLift = 0.035f;
    const Array3D& elev = arch.elevation;
    if (level < 0 || level >= elev.depth) return;
    auto z = [&](int x, int y) { return elev.f32(level, x, y) + kLift; };
    constexpr float kStep = 1.0f; // a floor upstairs is level; a foundation is 2.25 below the level
    const bool ground = level == std::max(0, -arch.base_floor);
    auto tile = [&](int x, int y) {
        if (!tiles.tile(x, y)) return false;
        // The ground under a foundation or deck is hidden; its grid is on top.
        if (ground && lot_edit::platform_tile(arch, x, y)) return false;
        if (ground) return true; // hills may be steep
        const float h[4] = {z(x, y), z(x + 1, y), z(x + 1, y + 1), z(x, y + 1)};
        return *std::max_element(h, h + 4) - *std::min_element(h, h + 4) < kStep;
    };
    for (int y = 0; y <= tiles.height; ++y) {
        for (int x = 0; x < tiles.width; ++x) {
            if (!tile(x, y) && !tile(x, y - 1)) continue;
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            const gfx::Vec3 q[4] = {{fx, fy - kHalf, z(x, y)}, {fx + 1, fy - kHalf, z(x + 1, y)}, {fx + 1, fy + kHalf, z(x + 1, y)}, {fx, fy + kHalf, z(x, y)}};
            add_quad(v, idx, q);
        }
    }
    for (int x = 0; x <= tiles.width; ++x) {
        for (int y = 0; y < tiles.height; ++y) {
            if (!tile(x, y) && !tile(x - 1, y)) continue;
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            const gfx::Vec3 q[4] = {{fx - kHalf, fy, z(x, y)}, {fx + kHalf, fy, z(x, y)}, {fx + kHalf, fy + 1, z(x, y + 1)}, {fx - kHalf, fy + 1, z(x, y + 1)}};
            add_quad(v, idx, q);
        }
    }
}

// The Wall and Room tools' cursor: a post standing at a corner with a square
// at its foot.
void corner_marker(const LotArchitecture& arch, int level, lot_edit::GridPoint c, std::vector<float>& v, std::vector<uint32_t>& idx)
{
    const float z = level >= 0 && level < arch.elevation.depth && lot_edit::on_lot(arch, level, c) ? lot_edit::corner_height(arch, level, c) : 0.0f;
    const float x = static_cast<float>(c.x), y = static_cast<float>(c.y);
    constexpr float kFoot = 0.2f, kPost = 0.04f, kHeight = 1.2f, kLift = 0.03f;
    const gfx::Vec3 foot[4] = {{x - kFoot, y - kFoot, z + kLift}, {x + kFoot, y - kFoot, z + kLift}, {x + kFoot, y + kFoot, z + kLift}, {x - kFoot, y + kFoot, z + kLift}};
    add_quad(v, idx, foot);
    // The post's four sides.
    const float h = z + kHeight;
    const float px[5] = {x - kPost, x + kPost, x + kPost, x - kPost, x - kPost};
    const float py[5] = {y - kPost, y - kPost, y + kPost, y + kPost, y - kPost};
    for (int i = 0; i < 4; ++i) {
        const gfx::Vec3 q[4] = {{px[i], py[i], z}, {px[i + 1], py[i + 1], z}, {px[i + 1], py[i + 1], h}, {px[i], py[i], h}};
        add_quad(v, idx, q);
    }
}

// Lays `value` on one tile of a preview's own grid (no checks: the preview
// shows what the edit itself decides).
void ghost_tile(LotArchitecture& ghost, int level, int x, int y, std::string_view value)
{
    const Array3D& pat = ghost.floor_patterns;
    if (level < 0 || level >= pat.depth || x < 0 || y < 0 || x >= pat.width || y >= pat.height) return;
    const uint16_t id = lot_edit::intern(ghost.floor_map, value);
    for (int k = 0; k < 4; ++k) lot_edit::set_u16(ghost.floor_patterns, level, x, y, k, id);
}

} // namespace

bool NeighborhoodView::add_build_level()
{
    if (!build_mode()) return false;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    auto current = lot_architecture(lot, error);
    if (!current) return false;
    if (!m_room1_left.contains(lot.id)) m_room1_left[lot.id] = lot_edit::room1_convention(*current);
    LotArchitecture changed = *current;
    const int level = lot_edit::add_level(changed);
    if (level < 0) return false;
    // Nothing is built yet, so there's nothing to undo.
    m_edited_arch[lot.id] = std::move(changed);
    rebuild_architecture(nullptr);
    log::info("Build mode: lot {} has a new floor level {} to build on", lot.id, level);
    return true;
}

std::optional<LotArchitecture> NeighborhoodView::lot_architecture(const LotRecord& lot, std::string& error) const
{
    if (auto it = m_edited_arch.find(lot.id); it != m_edited_arch.end()) return it->second;
    if (!lot.package) {
        error = "the lot has no package";
        return std::nullopt;
    }
    return LotArchitecture::load(*lot.package, error);
}

bool NeighborhoodView::build_mode() const
{
    return m_build_mode && m_selected >= 0;
}

void NeighborhoodView::set_build_mode(bool on)
{
    on = on && m_selected >= 0 && m_lot_contents_start > 0;
    if (on == m_build_mode) return;
    m_build_mode = on;
    if (on) {
        // Time stops while building, as in the game.
        m_build_resume_speed = m_clock.speed();
        m_clock.set_speed(0);
        m_pie.reset();
        // Where the floors are, for the mouse.
        std::string error;
        const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
        auto arch = lot_architecture(lot, error);
        const auto inputs = m_lot_walk_inputs.find(lot.id);
        m_buy_floor = !arch ? LotWalkMap{}
            : inputs == m_lot_walk_inputs.end() ? LotWalkMap(*arch, {}, {})
                                                : LotWalkMap(*arch, {}, inputs->second.passages, inputs->second.stairs);
        log::info("Build mode: lot {}, {}", lot.id, m_lot_funds ? std::format("{} to spend", money(*m_lot_funds)) : std::string("no family funds"));
    } else {
        drop_build_tool();
        cancel_purchase();
        clear_build_grid();
        m_clock.set_speed(m_build_resume_speed);
    }
}

bool NeighborhoodView::holding_build_tool() const
{
    return m_build_tool.kind != BuildTool::Kind::None;
}

void NeighborhoodView::drop_build_tool()
{
    m_build_tool = {};
    m_build_dragging = false;
    m_build_hovering = false;
    clear_build_preview();
}

bool NeighborhoodView::hold_build_tool(const BuyItem& item)
{
    if (!build_mode()) return false;
    BuildTool tool;
    tool.name = item.name;
    tool.price = item.price;
    switch (item.kind) {
    case BuyItem::Kind::Tool:
        if (item.tool == "wall") tool.kind = BuildTool::Kind::Wall;
        else if (item.tool == "room") tool.kind = BuildTool::Kind::Room;
        else if (item.tool == "foundation" || item.tool == "deck" || item.tool == "pool") {
            tool.kind = BuildTool::Kind::Platform;
            tool.value = item.tool;
        } else if (item.tool.starts_with("roof:")) {
            tool.kind = BuildTool::Kind::Roof;
            tool.value = item.tool.substr(5);
        } else if (item.tool == "raise" || item.tool == "lower" || item.tool == "level" || item.tool == "smooth" || item.tool == "water") {
            tool.kind = BuildTool::Kind::Terrain;
            tool.value = item.tool;
        } else return false;
        break;
    case BuyItem::Kind::Floor:
        tool.kind = BuildTool::Kind::Floor;
        tool.value = covering_value(item.guid);
        break;
    case BuyItem::Kind::Wall:
        tool.kind = BuildTool::Kind::WallCovering;
        tool.value = covering_value(item.guid);
        break;
    case BuyItem::Kind::Fence:
        tool.kind = BuildTool::Kind::Fence;
        tool.guid = item.guid;
        break;
    case BuyItem::Kind::TerrainPaint:
        tool.kind = BuildTool::Kind::Paint;
        tool.value = item.material;
        break;
    case BuyItem::Kind::Roof: {
        // A roof pattern covers every roof on the lot at once, and the ones
        // built after.
        m_build_roof_pattern = item.guid;
        drop_build_tool();
        cancel_purchase();
        m_build_tool.name = item.name;
        const bool changed = apply_build_edit([&](LotArchitecture& arch, lot_edit::LineMap&) -> std::optional<int64_t> {
            if (lot_edit::set_roof_pattern(arch, item.guid) == 0) return std::nullopt;
            return int64_t{0};
        });
        if (changed) show_roofs(true);
        m_build_tool = {};
        log::info("Build mode: roofs now {}", item.name);
        return true;
    }
    case BuyItem::Kind::Object:
        // Doors, windows and the rest of Build mode's objects are held and
        // put down as Buy mode's are.
        drop_build_tool();
        return hold_purchase(item);
    default: return false;
    }
    drop_build_tool();
    cancel_purchase();
    m_build_tool = std::move(tool);
    log::info("Build mode: {} (§{} each)", m_build_tool.name, m_build_tool.price);
    return true;
}

bool NeighborhoodView::build_point(float nx, float ny, float& x, float& y) const
{
    // The terrain tools work the ground, whatever floor is looked at.
    if (m_build_tool.kind == BuildTool::Kind::Terrain) return cursor_floor(nx, ny, m_buy_floor.ground_level(), x, y) >= 0;
    return cursor_floor(nx, ny, m_view_level, x, y) >= 0;
}

int NeighborhoodView::wall_at_cursor(float nx, float ny, int& side) const
{
    if (m_selected < 0) return -1;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto edited = m_edited_arch.find(lot.id);
    std::string error;
    const std::optional<LotArchitecture> loaded = edited == m_edited_arch.end() ? lot_architecture(lot, error) : std::nullopt;
    const LotArchitecture* arch = edited != m_edited_arch.end() ? &edited->second : loaded ? &*loaded : nullptr;
    auto levels = m_lot_levels.find(lot.id);
    if (!arch || levels == m_lot_levels.end()) return -1;
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    const float t = first_solid_hit(a, b);
    if (t > 1) return -1;
    const gfx::Vec3 p = a + (b - a) * t;
    // The wall on this floor whose face holds the point.
    const WallGraph& g = arch->wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> at;
    for (const auto& pos : g.positions) at[pos.id] = &pos;
    int best = -1;
    float best_d = kWallThickness + 0.05f;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (i >= levels->second.line_level.size() || levels->second.line_level[i] != m_view_level) continue;
        if (wall_line_type(*arch, i) != WallLayer::Normal) continue;
        auto pa = at.find(g.lines[i].from), pb = at.find(g.lines[i].to);
        if (pa == at.end() || pb == at.end()) continue;
        const float ax = pa->second->x, ay = pa->second->y, dx = pb->second->x - ax, dy = pb->second->y - ay;
        const float len2 = dx * dx + dy * dy;
        if (len2 <= 0) continue;
        const float u = std::clamp(((p.x - ax) * dx + (p.y - ay) * dy) / len2, 0.0f, 1.0f);
        const float d = std::hypot(p.x - (ax + dx * u), p.y - (ay + dy * u));
        if (d < best_d) best_d = d, best = static_cast<int>(i);
    }
    if (best < 0) return -1;
    // The face hit; on the wall's top, the side toward the camera.
    side = lot_edit::wall_side_facing(*arch, static_cast<size_t>(best), best_d > kWallThickness * 0.5f ? p.x : a.x,
        best_d > kWallThickness * 0.5f ? p.y : a.y);
    return best;
}

bool NeighborhoodView::build_event(const SDL_Event& ev)
{
    if (!build_mode()) return false;
    if (ev.type == SDL_EVENT_KEY_DOWN && (ev.key.mod & SDL_KMOD_CTRL)) {
        if (ev.key.key == SDLK_Z) {
            build_undo();
            return true;
        }
        if (ev.key.key == SDLK_Y) {
            build_redo();
            return true;
        }
    }
    if (!holding_build_tool()) return false;
    using K = BuildTool::Kind;
    const K kind = m_build_tool.kind;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (ev.button.button != SDL_BUTTON_LEFT) return false;
        float nx = 0, ny = 0, x = 0, y = 0;
        if (!mouse_in_window(nx, ny)) return true;
        const SDL_Keymod mod = SDL_GetModState();
        if (kind == K::WallCovering) {
            int side = 0;
            const int line = wall_at_cursor(nx, ny, side);
            if (line < 0) return true;
            const bool room = (mod & SDL_KMOD_SHIFT) != 0;
            const std::string value = (mod & SDL_KMOD_CTRL) ? std::string(lot_edit::kDefaultWallPattern) : m_build_tool.value;
            const int price = (mod & SDL_KMOD_CTRL) ? 0 : m_build_tool.price;
            apply_build_edit([&](LotArchitecture& arch, lot_edit::LineMap&) -> std::optional<int64_t> {
                const size_t n = room ? lot_edit::paint_wall_room(arch, static_cast<size_t>(line), side, value)
                                      : (lot_edit::paint_wall_side(arch, static_cast<size_t>(line), side, value) ? 1 : 0);
                if (n == 0) return std::nullopt;
                return static_cast<int64_t>(n) * price;
            });
            m_build_hovering = false;
            update_build_hover(nx, ny);
            return true;
        }
        if (kind == K::Floor && (mod & SDL_KMOD_SHIFT)) {
            if (!build_point(nx, ny, x, y)) return true;
            const std::string value = (mod & SDL_KMOD_CTRL) ? std::string() : m_build_tool.value;
            const int level = m_view_level;
            apply_build_edit([&](LotArchitecture& arch, lot_edit::LineMap&) -> std::optional<int64_t> {
                const size_t n = lot_edit::paint_floor_room(arch, level, x, y, value);
                if (n == 0) return std::nullopt;
                return (value.empty() ? -1 : 1) * static_cast<int64_t>(n) * m_build_tool.price;
            });
            return true;
        }
        if (kind == K::Paint) {
            // Painted on the ground, whatever floor is looked at.
            const int ground = m_lot_levels.contains(m_lots[static_cast<size_t>(m_selected)].id) ? m_lot_levels[m_lots[static_cast<size_t>(m_selected)].id].ground : 0;
            if (cursor_floor(nx, ny, ground, x, y) < 0) return true;
            m_build_erasing = (mod & SDL_KMOD_CTRL) != 0;
            m_paint_stroke.assign(1, {x, y});
            m_build_dragging = true;
            preview_paint_stroke();
            return true;
        }
        if (!build_point(nx, ny, x, y)) return true;
        m_build_level = m_view_level;
        m_build_erasing = (mod & SDL_KMOD_CTRL) != 0;
        if (kind == K::Floor || kind == K::Platform) m_build_from = {static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y))};
        else m_build_from = {static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
        m_build_to = m_build_from;
        m_build_dragging = true;
        update_build_preview();
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!m_build_dragging) {
            float nx = 0, ny = 0;
            if (mouse_in_window(nx, ny)) update_build_hover(nx, ny);
            return false;
        }
        float nx = 0, ny = 0, x = 0, y = 0;
        if (kind == K::Paint) {
            const int ground = m_lot_levels[m_lots[static_cast<size_t>(m_selected)].id].ground;
            if (!mouse_in_window(nx, ny) || cursor_floor(nx, ny, ground, x, y) < 0) return false;
            const auto& last = m_paint_stroke.back();
            if (std::hypot(x - last[0], y - last[1]) < 0.25f) return false;
            m_paint_stroke.push_back({x, y});
            preview_paint_stroke();
            return false;
        }
        if (!mouse_in_window(nx, ny) || !build_point(nx, ny, x, y)) return false;
        lot_edit::GridPoint to;
        if (kind == K::Floor || kind == K::Platform) to = {static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y))};
        else to = {static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
        if (kind == K::Wall || kind == K::Fence) to = lot_edit::snap_run(m_build_from, to);
        if (!(to == m_build_to)) {
            m_build_to = to;
            update_build_preview();
        }
        return false; // the camera still sees the mouse move
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (ev.button.button != SDL_BUTTON_LEFT || !m_build_dragging) return false;
        finish_build_drag();
        float nx = 0, ny = 0;
        m_build_hovering = false;
        if (mouse_in_window(nx, ny)) update_build_hover(nx, ny);
        return true;
    }
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE && m_build_dragging) {
            m_build_dragging = false;
            clear_build_preview();
            if (kind == K::Paint && m_selected >= 0) load_lot_ground(m_lots[static_cast<size_t>(m_selected)]);
            return true;
        }
        // Ctrl turns the hover preview into what would be taken away.
        if (!m_build_dragging && (ev.key.key == SDLK_LCTRL || ev.key.key == SDLK_RCTRL)) {
            float nx = 0, ny = 0;
            m_build_hovering = false;
            if (mouse_in_window(nx, ny)) update_build_hover(nx, ny);
        }
        return false;
    default: return false;
    }
}

void NeighborhoodView::finish_build_drag()
{
    m_build_dragging = false;
    clear_build_preview();
    using K = BuildTool::Kind;
    const K kind = m_build_tool.kind;
    const lot_edit::GridPoint from = m_build_from, to = m_build_to;
    const int level = m_build_level;
    const bool erase = m_build_erasing;
    const int price = m_build_tool.price;
    const std::string value = m_build_tool.value;
    const uint32_t guid = m_build_tool.guid;
    if (m_selected < 0) return;
    const int32_t lot_id = m_lots[static_cast<size_t>(m_selected)].id;
    if (kind == K::Paint) {
        const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
        const GroundPaint own = own_ground_paint(lot);
        const auto stroke = std::move(m_paint_stroke);
        m_paint_stroke.clear();
        const bool painted = apply_build_edit([&](LotArchitecture& arch, lot_edit::LineMap&) -> std::optional<int64_t> {
            if (lot_edit::paint_ground(arch, own, value, stroke, erase, m_brush_radius) == 0) return std::nullopt;
            return int64_t{0};
        });
        // Nothing changed: the stroke shown comes off again.
        if (!painted) load_lot_ground(lot);
        return;
    }
    const std::vector<float> own_water = kind == K::Terrain && value == "water" ? own_ground_water(m_lots[static_cast<size_t>(m_selected)]) : std::vector<float>{};
    const bool done = apply_build_edit([&](LotArchitecture& arch, lot_edit::LineMap& map) -> std::optional<int64_t> {
        std::vector<std::pair<lot_edit::GridPoint, lot_edit::GridPoint>> runs;
        if (kind == K::Wall) {
            if (!lot_edit::is_wall_run(from, to)) return std::nullopt;
            runs.emplace_back(from, to);
        } else if (kind == K::Room) {
            runs = lot_edit::room_outline(from, to);
        }
        if (kind == K::Wall || kind == K::Room) {
            if (erase) {
                // Walls with a door or window in them stay.
                std::vector<bool> kept(arch.wall_graph.lines.size(), false);
                if (auto o = m_lot_openings.find(lot_id); o != m_lot_openings.end()) {
                    for (const WallOpening& opening : o->second) {
                        const int line = wall_line_of(arch, opening);
                        if (line >= 0 && static_cast<size_t>(line) < kept.size()) kept[static_cast<size_t>(line)] = true;
                    }
                }
                size_t removed = 0;
                lot_edit::LineMap total(arch.wall_graph.lines.size());
                for (size_t i = 0; i < total.size(); ++i) total[i] = static_cast<int>(i);
                for (const auto& [a, b] : runs) {
                    lot_edit::LineMap step;
                    std::vector<bool> keep_now(arch.wall_graph.lines.size(), false);
                    for (size_t i = 0; i < total.size(); ++i) {
                        if (total[i] >= 0 && kept[i]) keep_now[static_cast<size_t>(total[i])] = true;
                    }
                    removed += lot_edit::remove_walls(arch, level, a, b, &step, &keep_now);
                    for (int& t : total) t = t >= 0 && static_cast<size_t>(t) < step.size() ? step[static_cast<size_t>(t)] : -1;
                }
                if (removed == 0) return std::nullopt;
                map = std::move(total);
                return -static_cast<int64_t>(removed) * price;
            }
            int rw = 0, rh = 0;
            const std::vector<int> rooms_before = lot_edit::tile_rooms(arch, level, rw, rh);
            size_t built = 0;
            for (const auto& [a, b] : runs) built += lot_edit::add_walls(arch, level, a, b);
            if (built == 0) return std::nullopt;
            // Upstairs, rooms closed in get a floor, except over stairs.
            std::vector<lot_edit::GridPoint> stair_holes;
            if (auto inputs = m_lot_walk_inputs.find(lot_id); inputs != m_lot_walk_inputs.end()) {
                for (const auto& s : inputs->second.stairs) {
                    if (!s.straight) continue;
                    const int dx = static_cast<int>(std::lround(-std::sin(s.yaw))), dy = static_cast<int>(std::lround(std::cos(s.yaw)));
                    for (int k = 0; k < 4; ++k) {
                        stair_holes.push_back({static_cast<int>(std::floor(s.x)) + k * dx, static_cast<int>(std::floor(s.y)) + k * dy});
                    }
                }
            }
            const size_t floored = lot_edit::floor_closed_rooms(arch, level, rooms_before, lot_edit::kUpstairsFloor, stair_holes);
            if (floored > 0) log::info("Build mode: {} tiles of floor laid in the room closed in upstairs", floored);
            // The ground under new walls is levelled to where the drag began.
            if (level == std::max(0, -arch.base_floor)) {
                const float height = lot_edit::corner_height(arch, level, from);
                for (const auto& [a, b] : runs) lot_edit::flatten(arch, level, lot_edit::run_corners(a, b), height);
            }
            return static_cast<int64_t>(built) * price;
        }
        if (kind == K::Platform && value == "pool") {
            // Pools are dug into the ground, whatever floor is looked at, from
            // under what stands there.
            const int x0 = std::min(from.x, to.x), x1 = std::max(from.x, to.x), y0 = std::min(from.y, to.y), y1 = std::max(from.y, to.y);
            if (!erase && m_selected >= 0) {
                const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
                const auto levels = m_lot_levels.find(lot.id);
                const int ground = std::max(0, -arch.base_floor);
                for (const Pickable& p : m_lot_pickables[lot.id]) {
                    const int px = static_cast<int>(std::floor(p.local.m[12])), py = static_cast<int>(std::floor(p.local.m[13]));
                    if (px < x0 || px > x1 || py < y0 || py > y1) continue;
                    if (levels != m_lot_levels.end() && p.offset < levels->second.content_level.size() &&
                        levels->second.content_level[p.offset] >= kHiddenLevel) {
                        continue;
                    }
                    if (std::abs(p.local.m[14] - lot_edit::corner_height(arch, ground, {px, py})) > 0.5f) continue;
                    m_build_why = "something stands there";
                    return std::nullopt;
                }
            }
            std::string why;
            const size_t n = erase ? lot_edit::remove_pool(arch, x0, y0, x1, y1) : lot_edit::add_pool(arch, x0, y0, x1, y1, &why);
            if (n == 0) {
                if (!why.empty()) {
                    m_build_why = why;
                    log::info("Build mode: can't: {}", why);
                }
                return std::nullopt;
            }
            return (erase ? -1 : 1) * static_cast<int64_t>(n) * price;
        }
        if (kind == K::Platform) {
            // Foundations and decks go on the ground, whatever floor is looked at.
            const auto& style = value == "deck" ? lot_edit::kDeck : lot_edit::kFoundation;
            std::string why;
            const size_t n = erase ? lot_edit::remove_platform(arch, from.x, from.y, to.x, to.y, &why)
                                   : lot_edit::add_platform(arch, from.x, from.y, to.x, to.y, style, &why);
            if (n == 0) {
                if (!why.empty()) {
                    m_build_why = why;
                    log::info("Build mode: can't: {}", why);
                }
                return std::nullopt;
            }
            return (erase ? -1 : 1) * static_cast<int64_t>(n) * price;
        }
        if (kind == K::Roof) {
            if (erase) {
                const size_t removed = lot_edit::remove_roofs(arch, level, from, to, &map);
                if (removed == 0) return std::nullopt;
                return int64_t{0};
            }
            if (!lot_edit::add_roof(arch, level, from, to, std::atoi(value.c_str()), m_build_roof_pattern)) return std::nullopt;
            return int64_t{0};
        }
        if (kind == K::Terrain && value == "water") {
            // A click fills the dip there with a pond (Ctrl drains it).
            std::string why;
            const size_t n = erase ? lot_edit::drain_pond(arch, own_water, to) : lot_edit::fill_pond(arch, own_water, to, &why);
            if (n == 0) {
                if (!why.empty()) {
                    m_build_why = why;
                    log::info("Build mode: can't: {}", why);
                }
                return std::nullopt;
            }
            return erase ? int64_t{0} : static_cast<int64_t>(n) * price;
        }
        if (kind == K::Terrain) {
            // Raise and Lower move the ground under the drag a step (Ctrl the
            // other way); Level brings it to the height where the drag began;
            // Smooth evens out the bumps.
            const int ground = std::max(0, -arch.base_floor);
            const auto corners = lot_edit::sculptable_corners(arch, from, to);
            size_t n = 0;
            if (value == "smooth") {
                n = lot_edit::smooth_ground(arch, corners);
            } else if (value == "level") {
                n = lot_edit::flatten(arch, ground, corners, lot_edit::corner_height(arch, ground, from));
            } else {
                const float step = (value == "raise") != erase ? lot_edit::kTerrainStep : -lot_edit::kTerrainStep;
                n = lot_edit::raise_ground(arch, corners, step);
            }
            if (n == 0) return std::nullopt;
            return static_cast<int64_t>(n) * price;
        }
        if (kind == K::Fence) {
            if (!lot_edit::is_wall_run(from, to)) return std::nullopt;
            if (erase) {
                const size_t removed = lot_edit::remove_fences(arch, level, from, to, &map);
                if (removed == 0) return std::nullopt;
                return -static_cast<int64_t>(removed) * price;
            }
            const size_t built = lot_edit::add_fence(arch, level, from, to, guid);
            if (built == 0) return std::nullopt;
            return static_cast<int64_t>(built) * price;
        }
        if (kind == K::Floor) {
            const size_t n = lot_edit::paint_floor(arch, level, from.x, from.y, to.x, to.y, erase ? std::string_view() : std::string_view(value));
            if (n == 0) return std::nullopt;
            // New floor on the ground lies flat.
            if (!erase && level == std::max(0, -arch.base_floor)) {
                lot_edit::flatten(arch, level, lot_edit::tile_corners(from.x, from.y, to.x, to.y), lot_edit::corner_height(arch, level, from));
            }
            return (erase ? -1 : 1) * static_cast<int64_t>(n) * price;
        }
        return std::nullopt;
    });
    // A new roof is seen with roofs on.
    if (done && kind == K::Roof && !erase) show_roofs(true);
}

bool NeighborhoodView::apply_build_edit(const std::function<std::optional<int64_t>(LotArchitecture&, lot_edit::LineMap&)>& edit)
{
    if (m_selected < 0) return false;
    m_room_lot = -1; // the rooms are worked out again
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    auto current = lot_architecture(lot, error);
    if (!current) {
        log::warn("Build mode: lot {} has no architecture to change: {}", lot.id, error);
        return false;
    }
    if (!m_room1_left.contains(lot.id)) m_room1_left[lot.id] = lot_edit::room1_convention(*current);
    LotArchitecture changed = *current;
    lot_edit::LineMap map;
    const std::optional<int64_t> cost = edit(changed, map);
    if (!cost) return false;
    if (m_lot_funds && *cost > 0 && *m_lot_funds < *cost) {
        m_build_why = std::format("that costs {}, and the family has {}", money(*cost), money(*m_lot_funds));
        log::info("Build mode: can't afford it: {}", m_build_why);
        return false;
    }
    lot_edit::update_rooms(changed, m_room1_left[lot.id]);
    m_build_history[lot.id].push(*current, m_lot_funds.value_or(0));
    m_build_steps[lot.id].push_back({});
    m_build_undone[lot.id].clear();
    if (m_lot_funds) *m_lot_funds -= *cost;
    const bool ground = changed.elevation.data != current->elevation.data || changed.painted != current->painted || changed.water != current->water;
    m_edited_arch[lot.id] = std::move(changed);
    m_build_why.clear();
    rebuild_architecture(map.empty() ? nullptr : &map, ground);
    // Stairs against a foundation or deck that came or went change length.
    sync_stairs();
    log::info("Build mode: {} ({}){}", m_build_tool.name, money(*cost), m_lot_funds ? std::format(", {} left", money(*m_lot_funds)) : std::string());
    return true;
}

void NeighborhoodView::note_build_step(const BuildStep& step)
{
    if (!build_mode()) return;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    m_build_steps[lot].push_back(step);
    m_build_undone[lot].clear();
}

bool NeighborhoodView::build_undo()
{
    if (!build_mode()) return false;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    auto& steps = m_build_steps[lot];
    if (steps.empty()) return false;
    cancel_purchase();
    const BuildStep step = steps.back();
    if (step.kind == BuildStep::Arch) {
        if (!arch_undo()) return false;
    } else {
        replay_object_step(step, true);
    }
    steps.pop_back();
    m_build_undone[lot].push_back(step);
    return true;
}

bool NeighborhoodView::build_redo()
{
    if (!build_mode()) return false;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    auto& undone = m_build_undone[lot];
    if (undone.empty()) return false;
    cancel_purchase();
    const BuildStep step = undone.back();
    if (step.kind == BuildStep::Arch) {
        if (!arch_redo()) return false;
    } else {
        replay_object_step(step, false);
    }
    undone.pop_back();
    m_build_steps[lot].push_back(step);
    return true;
}

void NeighborhoodView::replay_object_step(const BuildStep& step, bool undo)
{
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    auto& pickables = m_lot_pickables[lot];
    if (step.pickable >= pickables.size()) return;
    Pickable& p = pickables[step.pickable];
    auto& walk = m_lot_walk_inputs[lot];
    std::string name = p.resource;
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool stairs = name.find("staircase") != std::string::npos;
    auto footprint = [&]() -> std::optional<LotWalkMap::Footprint> {
        auto fp = m_footprints.find(p.resource + "_cres");
        if (stairs || fp == m_footprints.end() || !fp->second) return std::nullopt;
        LotWalkMap::Footprint f;
        f.min[0] = (*fp->second)[0], f.min[1] = (*fp->second)[1], f.max[0] = (*fp->second)[2], f.max[1] = (*fp->second)[3];
        std::copy(p.local.m, p.local.m + 16, f.transform);
        return f;
    };
    auto drop_footprint = [&]() {
        std::erase_if(walk.objects, [&](const LotWalkMap::Footprint& f) { return std::equal(f.transform, f.transform + 16, p.local.m); });
    };
    // Bought and taken back, or sold and bought back: there or not, and paid for.
    auto set_there = [&](bool there, int64_t money) {
        if (there) {
            show_lot_object(step.pickable, true);
            m_lot_sold[lot].erase(p.object_id);
            for (const auto& b : m_lot_bought[lot]) {
                if (b.offset == p.offset) add_bought_vm_object(b.guid, b.object_id);
            }
            if (auto f = footprint()) walk.objects.push_back(*f);
            if (m_lot_funds) *m_lot_funds -= money;
        } else {
            drop_footprint();
            show_lot_object(step.pickable, false);
            m_lot_sold[lot].insert(p.object_id);
            m_vm_objects.erase(static_cast<int16_t>(p.object_id));
            std::erase(m_vm.object_ids, static_cast<int16_t>(p.object_id));
            if (m_lot_funds) *m_lot_funds += money;
        }
    };
    switch (step.kind) {
    case BuildStep::Bought: set_there(!undo, step.money); break;
    case BuildStep::Sold: set_there(undo, step.money); break;
    case BuildStep::Moved: {
        drop_footprint();
        p.local = undo ? step.before : step.after;
        const gfx::Mat4 world = m_lot_world * p.local;
        if (auto c = m_lot_contents.find(lot); c != m_lot_contents.end() && p.offset < c->second.size()) c->second[p.offset].world = world;
        const size_t instance = m_lot_contents_start + p.offset;
        if (instance < m_instances.size()) m_instances[instance].world = world;
        auto& levels = m_lot_levels[lot];
        if (p.offset < levels.content_spots.size()) levels.content_spots[p.offset].clear();
        show_lot_object(step.pickable, true);
        if (auto f = footprint()) walk.objects.push_back(*f);
        break;
    }
    case BuildStep::Arch: break;
    }
    log::info("Build mode: {} {}", undo ? "undid" : "redid", p.resource);
    rebuild_walk_map();
    sync_openings();
}

bool NeighborhoodView::arch_undo()
{
    if (!build_mode()) return false;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto history = m_build_history.find(lot.id);
    auto arch = m_edited_arch.find(lot.id);
    if (history == m_build_history.end() || arch == m_edited_arch.end()) return false;
    const LotArchitecture before = arch->second;
    int64_t funds = m_lot_funds.value_or(0);
    if (!history->second.undo(arch->second, &funds)) return false;
    if (m_lot_funds) m_lot_funds = funds;
    // Undoing a change that took walls down brings back lines in between the
    // others: the doors and windows on walls are matched again by position.
    lot_edit::LineMap map(before.wall_graph.lines.size(), -1);
    for (size_t i = 0; i < before.wall_graph.lines.size(); ++i) {
        const auto& l = before.wall_graph.lines[i];
        for (size_t j = 0; j < arch->second.wall_graph.lines.size(); ++j) {
            const auto& m = arch->second.wall_graph.lines[j];
            if (m.layer == l.layer && m.from == l.from && m.to == l.to) {
                map[i] = static_cast<int>(j);
                break;
            }
        }
    }
    rebuild_architecture(&map, before.elevation.data != arch->second.elevation.data || before.painted != arch->second.painted || before.water != arch->second.water);
    sync_stairs();
    log::info("Build mode: undone");
    return true;
}

bool NeighborhoodView::arch_redo()
{
    if (!build_mode()) return false;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto history = m_build_history.find(lot.id);
    auto arch = m_edited_arch.find(lot.id);
    if (history == m_build_history.end() || arch == m_edited_arch.end()) return false;
    const LotArchitecture before = arch->second;
    int64_t funds = m_lot_funds.value_or(0);
    if (!history->second.redo(arch->second, &funds)) return false;
    if (m_lot_funds) m_lot_funds = funds;
    lot_edit::LineMap map(before.wall_graph.lines.size(), -1);
    for (size_t i = 0; i < before.wall_graph.lines.size(); ++i) {
        const auto& l = before.wall_graph.lines[i];
        for (size_t j = 0; j < arch->second.wall_graph.lines.size(); ++j) {
            const auto& m = arch->second.wall_graph.lines[j];
            if (m.layer == l.layer && m.from == l.from && m.to == l.to) {
                map[i] = static_cast<int>(j);
                break;
            }
        }
    }
    rebuild_architecture(&map, before.elevation.data != arch->second.elevation.data || before.painted != arch->second.painted || before.water != arch->second.water);
    sync_stairs();
    log::info("Build mode: redone");
    return true;
}

void NeighborhoodView::rebuild_architecture(const lot_edit::LineMap* map, bool ground)
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto old_levels = m_lot_levels.find(lot.id);
    auto contents = m_lot_contents.find(lot.id);
    if (old_levels == m_lot_levels.end() || contents == m_lot_contents.end()) return;
    LotLevels& old = old_levels->second;
    const auto started = std::chrono::steady_clock::now();

    // The old pieces' models go; their instances are used again.
    std::vector<size_t> slots;
    std::set<int> models;
    gfx::Mat4 world = gfx::Mat4::game_to_view() * lot.world;
    for (const LotLevels::Piece& piece : old.pieces) {
        if (piece.content < contents->second.size()) {
            world = contents->second[piece.content].world;
            if (std::find(slots.begin(), slots.end(), piece.content) == slots.end()) slots.push_back(piece.content);
        }
        if (piece.model >= 0) models.insert(piece.model);
    }
    for (int model : models) m_model_renderer.remove(model);
    std::sort(slots.begin(), slots.end());

    LotLevels fresh;
    std::vector<bool> cut;
    const auto openings = m_lot_openings.find(lot.id);
    architecture_pieces(lot, openings == m_lot_openings.end() ? std::vector<WallOpening>{} : openings->second, cut, fresh);
    fresh.content_level = std::move(old.content_level);
    fresh.content_spots = std::move(old.content_spots);
    // A basement dug (or undone) moves every level's index.
    if (const int shift = fresh.ground - old.ground; shift != 0) {
        for (int& level : fresh.content_level) {
            if (level >= 0 && level < kHiddenLevel) level = std::max(0, level + shift);
        }
        m_view_level += shift;
        m_build_level = std::max(0, m_build_level + shift);
    }
    if (map) {
        for (auto& spots : fresh.content_spots) {
            for (LotLevels::WallSpot& spot : spots) {
                if (spot.line >= 0) spot.line = static_cast<size_t>(spot.line) < map->size() ? (*map)[static_cast<size_t>(spot.line)] : -1;
            }
        }
    }
    // Each piece takes a slot; more pieces than slots go on the end, and
    // slots left over are emptied.
    size_t next_slot = 0;
    for (LotLevels::Piece& piece : fresh.pieces) {
        // Copies (views that came out the same) share a model but each has
        // its own instance.
        if (next_slot < slots.size()) {
            piece.content = slots[next_slot++];
            contents->second[piece.content] = {piece.model, world};
        } else {
            // A new instance after the lot's others (before what follows
            // them in the scene, such as the plumbob).
            piece.content = contents->second.size();
            contents->second.push_back({piece.model, world});
            if (m_lot_contents_start > 0) {
                const size_t at = std::min(m_lot_contents_start + piece.content, m_instances.size());
                m_instances.insert(m_instances.begin() + static_cast<std::ptrdiff_t>(at), gfx::ModelInstance{piece.model, world});
                if (m_plumbob_instance != SIZE_MAX && m_plumbob_instance >= at) ++m_plumbob_instance;
            }
            if (fresh.content_level.size() < contents->second.size()) fresh.content_level.resize(contents->second.size(), -1);
            if (fresh.content_spots.size() < contents->second.size()) fresh.content_spots.resize(contents->second.size());
        }
        if (m_lot_contents_start > 0 && m_lot_contents_start + piece.content < m_instances.size()) {
            m_instances[m_lot_contents_start + piece.content].model = piece.model;
            m_instances[m_lot_contents_start + piece.content].world = world;
        }
    }
    for (; next_slot < slots.size(); ++next_slot) {
        contents->second[slots[next_slot]].model = -1;
        if (m_lot_contents_start > 0 && m_lot_contents_start + slots[next_slot] < m_instances.size()) {
            m_instances[m_lot_contents_start + slots[next_slot]].model = -1;
        }
    }
    rebuild_fences(lot, fresh, contents->second, world);
    old = std::move(fresh);
    set_view_level(std::clamp(m_view_level, old.ground, std::max(old.ground, old.levels() - 1)));
    show_lot_view();
    // The lot's own ground, where it was levelled.
    if (ground) load_lot_ground(lot);
    // Where Sims can walk, and the floors Buy and Build mode point at.
    rebuild_walk_map();
    std::string error;
    if (auto arch = lot_architecture(lot, error)) {
        const auto& inputs = m_lot_walk_inputs[lot.id];
        m_buy_floor = LotWalkMap(*arch, {}, inputs.passages, inputs.stairs);
    }
    log::info("Build mode: lot {} rebuilt in {} ms ({} architecture models)", lot.id,
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count(), old.pieces.size());
    // The grid follows the levelled ground; the hover preview is made again
    // when the mouse next moves.
    clear_build_grid();
    if (!m_build_dragging) {
        m_build_hovering = false;
        clear_build_preview();
    }
    // The neighborhood's picture of the lot is built again when it's next seen.
    if (static_cast<size_t>(m_selected) < m_previews.size()) {
        LotPreview& preview = m_previews[static_cast<size_t>(m_selected)];
        if (preview.merged >= 0) m_model_renderer.remove(preview.merged);
        preview = {};
    }
}

void NeighborhoodView::clear_build_preview()
{
    for (int* id : {&m_build_preview, &m_build_preview_bad, &m_build_cursor}) {
        if (*id >= 0) m_model_renderer.remove(*id);
        *id = -1;
    }
    m_build_preview_count = 0;
    m_build_why.clear();
}

void NeighborhoodView::clear_build_grid()
{
    if (m_build_grid >= 0) m_model_renderer.remove(m_build_grid);
    m_build_grid = -1;
    m_build_grid_level = -1;
}

void NeighborhoodView::update_build_grid()
{
    if (!build_mode()) {
        clear_build_grid();
        return;
    }
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    if (m_build_grid_level == m_view_level && m_build_grid_lot == lot.id) return;
    clear_build_grid();
    m_build_grid_level = m_view_level;
    m_build_grid_lot = lot.id;
    std::string error;
    auto arch = lot_architecture(lot, error);
    if (!arch) return;
    std::vector<float> v;
    std::vector<uint32_t> idx;
    grid_lines(*arch, m_view_level, lot_edit::buildable_tiles(*arch, m_view_level), v, idx);
    if (idx.empty()) return;
    constexpr float kWhite[3] = {1, 1, 1};
    m_build_grid = m_model_renderer.add(color_model("build_grid", std::move(v), std::move(idx), kWhite, 0.4f, 4));
}

void NeighborhoodView::update_build_hover(float nx, float ny)
{
    if (!build_mode() || !holding_build_tool() || m_build_dragging) return;
    using K = BuildTool::Kind;
    const bool ctrl = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
    if (m_build_tool.kind == K::WallCovering) {
        int side = 0;
        const int line = wall_at_cursor(nx, ny, side);
        if (m_build_hovering && line == m_build_hover_line && side == m_build_hover_side && ctrl == m_build_erasing) return;
        m_build_hovering = true;
        m_build_hover_line = line;
        m_build_hover_side = side;
        m_build_erasing = ctrl;
        m_build_level = m_view_level;
        update_build_preview();
        return;
    }
    float x = 0, y = 0;
    if (!build_point(nx, ny, x, y)) {
        if (m_build_hovering) {
            m_build_hovering = false;
            clear_build_preview();
        }
        return;
    }
    const lot_edit::GridPoint at = m_build_tool.kind == K::Floor || m_build_tool.kind == K::Platform ? lot_edit::GridPoint{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y))}
                                                                 : lot_edit::GridPoint{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
    if (m_build_hovering && at == m_build_from && m_build_level == m_view_level && ctrl == m_build_erasing) return;
    m_build_hovering = true;
    m_build_from = m_build_to = at;
    m_build_level = m_view_level;
    m_build_erasing = ctrl;
    update_build_preview();
}

void NeighborhoodView::update_build_preview()
{
    clear_build_preview();
    if (m_selected < 0 || (!m_build_dragging && !m_build_hovering)) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    auto current = lot_architecture(lot, error);
    if (!current) return;
    using K = BuildTool::Kind;
    // What would be built (or taken away), and, red, what can't be.
    LotArchitecture ghost = bare_copy(*current), bad = bare_copy(*current);
    const lot_edit::BuildableTiles tiles = lot_edit::buildable_tiles(*current, m_build_level);
    std::vector<LotMesh> meshes, bad_meshes;
    std::vector<float> cursor_v;
    std::vector<uint32_t> cursor_idx;
    bool cursor_ok = true;
    int bad_count = 0;
    m_build_preview_ok = true;
    const auto catalog = [this](uint32_t guid) -> const std::string* {
        auto it = m_catalog_materials.find(guid);
        return it == m_catalog_materials.end() ? nullptr : &it->second;
    };
    const auto wall_meshes = [&](const LotArchitecture& a) {
        std::vector<LotMesh> out = build_walls(a, [&](const std::string& v) { return wall_material_name(v, catalog); });
        // Just proud of the walls already there.
        for (LotMesh& m : out) {
            for (size_t i = 0; i + 8 <= m.vertices.size(); i += 8) {
                m.vertices[i] += m.vertices[i + 3] * 0.02f;
                m.vertices[i + 1] += m.vertices[i + 4] * 0.02f;
                m.vertices[i + 2] += 0.01f;
            }
        }
        return out;
    };
    const auto floor_meshes = [&](const LotArchitecture& a, float lift) {
        std::vector<LotMesh> out = build_floors(a, [&](const std::string& v) { return floor_material_name(v, catalog); }, m_build_level);
        std::erase_if(out, [](const LotMesh& m) { return m.material == kFloorEdgeMaterial; });
        for (LotMesh& m : out) {
            for (size_t i = 0; i + 8 <= m.vertices.size(); i += 8) m.vertices[i + 2] += lift;
        }
        return out;
    };
    int depth_bias = 0;
    if (m_build_tool.kind == K::Wall || m_build_tool.kind == K::Room || m_build_tool.kind == K::Fence) {
        const bool fence = m_build_tool.kind == K::Fence;
        std::vector<std::pair<lot_edit::GridPoint, lot_edit::GridPoint>> runs;
        if (m_build_tool.kind == K::Wall || fence) {
            if (lot_edit::is_wall_run(m_build_from, m_build_to)) runs.emplace_back(m_build_from, m_build_to);
        } else {
            runs = lot_edit::room_outline(m_build_from, m_build_to);
        }
        for (const auto& [a, b] : runs) {
            for (const auto& [p, q] : lot_edit::run_segments(a, b)) {
                const int line = lot_edit::find_wall(*current, m_build_level, p, q);
                // New walls where there are none; taken down where there are
                // (fences by the Fence tool, walls by the others).
                const bool there = line >= 0 && (!m_build_erasing ||
                    (static_cast<uint32_t>(wall_line_type(*current, static_cast<size_t>(line))) > 255) == fence);
                if (m_build_erasing ? !there : line >= 0) continue;
                if (!m_build_erasing && !tiles.segment(p, q)) {
                    bad_count += static_cast<int>(lot_edit::add_walls(bad, m_build_level, p, q));
                    continue;
                }
                m_build_preview_count += static_cast<int>(lot_edit::add_walls(ghost, m_build_level, p, q));
            }
        }
        meshes = wall_meshes(ghost);
        bad_meshes = wall_meshes(bad);
        if (fence) {
            // A fence's ghost is a low wall, about a fence's height.
            for (auto* list : {&meshes, &bad_meshes}) {
                for (LotMesh& m : *list) {
                    for (size_t i = 0; i + 8 <= m.vertices.size(); i += 8) {
                        const float floor = lot_edit::corner_height(*current, m_build_level,
                            {static_cast<int>(std::lround(m.vertices[i])), static_cast<int>(std::lround(m.vertices[i + 1]))});
                        m.vertices[i + 2] = floor + (m.vertices[i + 2] - floor) * 0.35f;
                    }
                }
            }
        }
        // The cursor at the corner under the mouse: green where a wall can
        // start, red where none can.
        const lot_edit::GridPoint c = m_build_to;
        cursor_ok = false;
        for (int dx = -1; dx <= 1 && !cursor_ok; ++dx) {
            for (int dy = -1; dy <= 1 && !cursor_ok; ++dy) {
                if ((dx || dy) && lot_edit::on_lot(*current, m_build_level, c) && tiles.segment(c, {c.x + dx, c.y + dy})) cursor_ok = true;
            }
        }
        corner_marker(*current, m_build_level, c, cursor_v, cursor_idx);
    } else if (m_build_tool.kind == K::Roof) {
        // The roof as it would stand (its corners while it's still a point).
        if (m_build_from.x != m_build_to.x && m_build_from.y != m_build_to.y && !m_build_erasing) {
            LotArchitecture roofed = *current;
            if (lot_edit::add_roof(roofed, m_build_level, m_build_from, m_build_to, std::atoi(m_build_tool.value.c_str()), m_build_roof_pattern)) {
                if (!m_roof_styles_loaded) {
                    size_t failures = 0;
                    m_roof_styles = load_roof_styles(m_resources, failures);
                    m_roof_styles_loaded = true;
                }
                const RoofCollection one({roofed.roofs.back()}, roofed.elevation, roofed.base_floor);
                auto style = m_roof_styles.find(roofed.roofs.back().pattern);
                if (style == m_roof_styles.end()) style = m_roof_styles.find(kDefaultRoofStyle);
                if (style != m_roof_styles.end()) {
                    LotMesh parts[4] = {{style->second.top, {}, {}}, {style->second.edges, {}, {}}, {style->second.trim, {}, {}},
                        {style->second.under, {}, {}}};
                    one.build(parts[0], parts[1], parts[2], parts[3]);
                    Model model;
                    model.name = "build_preview";
                    for (const LotMesh& part : parts) {
                        if (part.indices.empty()) continue;
                        ModelMesh mesh;
                        mesh.material.texture = part.material + "_txtr";
                        for (float& d : mesh.material.diffuse) d = 0.8f;
                        mesh.vertices = part.vertices;
                        mesh.indices = part.indices;
                        model.meshes.push_back(std::move(mesh));
                    }
                    if (!model.meshes.empty()) m_build_preview = m_model_renderer.add(std::move(model));
                    m_build_preview_count = 1;
                }
            }
        }
        for (const lot_edit::GridPoint& c : {m_build_from, lot_edit::GridPoint{m_build_to.x, m_build_from.y}, m_build_to,
                 lot_edit::GridPoint{m_build_from.x, m_build_to.y}}) {
            corner_marker(*current, m_build_level, c, cursor_v, cursor_idx);
        }
    } else if (m_build_tool.kind == K::Platform && m_build_tool.value == "pool") {
        // The pool's water, where it would be dug (red where it can't).
        const int ground = std::max(0, -current->base_floor);
        const int x0 = std::min(m_build_from.x, m_build_to.x), x1 = std::max(m_build_from.x, m_build_to.x);
        const int y0 = std::min(m_build_from.y, m_build_to.y), y1 = std::max(m_build_from.y, m_build_to.y);
        std::string why;
        bool fits = true;
        if (!m_build_erasing) {
            LotArchitecture trial = *current;
            fits = lot_edit::add_pool(trial, x0, y0, x1, y1, &why) > 0;
        }
        for (int x = x0; x <= x1; ++x) {
            for (int y = y0; y <= y1; ++y) {
                if (x < 0 || y < 0 || x >= tiles.width || y >= tiles.height) continue;
                if (m_build_erasing ? !lot_edit::pool_tile(*current, x, y) : lot_edit::pool_tile(*current, x, y)) continue;
                ghost_tile(fits ? ghost : bad, ground, x, y, std::string(lot_edit::kPoolFloor));
                if (fits) ++m_build_preview_count;
                else ++bad_count;
            }
        }
        if (!fits) m_build_why = why;
        const int level = m_build_level;
        m_build_level = ground;
        meshes = floor_meshes(ghost, 0.03f);
        bad_meshes = floor_meshes(bad, 0.03f);
        m_build_level = level;
        depth_bias = 3;
    } else if (m_build_tool.kind == K::Platform) {
        // The platform's outline on the ground where it would stand (red where it can't).
        const int ground = std::max(0, -current->base_floor);
        const auto& style = m_build_tool.value == "deck" ? lot_edit::kDeck : lot_edit::kFoundation;
        const int x0 = std::min(m_build_from.x, m_build_to.x), x1 = std::max(m_build_from.x, m_build_to.x);
        const int y0 = std::min(m_build_from.y, m_build_to.y), y1 = std::max(m_build_from.y, m_build_to.y);
        std::string why;
        bool fits = true;
        if (!m_build_erasing) {
            LotArchitecture trial = *current;
            fits = lot_edit::add_platform(trial, x0, y0, x1, y1, style, &why) > 0;
        }
        for (int x = x0; x <= x1; ++x) {
            for (int y = y0; y <= y1; ++y) {
                if (x < 0 || y < 0 || x >= tiles.width || y >= tiles.height) continue;
                if (m_build_erasing && !lot_edit::platform_tile(*current, x, y)) continue;
                ghost_tile(fits ? ghost : bad, ground, x, y, std::string(style.floor));
                if (fits) ++m_build_preview_count;
                else ++bad_count;
            }
        }
        if (!fits) m_build_why = why;
        const int level = m_build_level;
        m_build_level = ground;
        // Laid on the ground it would stand on, as the game shows it.
        meshes = floor_meshes(ghost, 0.02f);
        bad_meshes = floor_meshes(bad, 0.02f);
        m_build_level = level;
        depth_bias = 3;
    } else if (m_build_tool.kind == K::Terrain) {
        // A post at each corner of the ground that would move (or the pond
        // would cover), and a red one at the corner under the mouse when it can't.
        const int ground = std::max(0, -current->base_floor);
        std::string why;
        const auto corners = m_build_tool.value != "water" ? lot_edit::sculptable_corners(*current, m_build_from, m_build_to)
                             : m_build_erasing ? lot_edit::pond_at(*current, own_ground_water(m_lots[static_cast<size_t>(m_selected)]), m_build_to)
                                               : lot_edit::pond_corners(*current, m_build_to, nullptr, &why);
        if (m_build_tool.value == "water" && corners.empty()) m_build_why = m_build_erasing ? "there's no pond there" : why;
        for (const lot_edit::GridPoint& c : corners) corner_marker(*current, ground, c, cursor_v, cursor_idx);
        // Draining a pond is free.
        m_build_preview_count = m_build_tool.value == "water" && m_build_erasing ? 0 : static_cast<int>(corners.size());
        if (corners.empty()) {
            cursor_ok = false;
            corner_marker(*current, ground, m_build_to, cursor_v, cursor_idx);
        }
    } else if (m_build_tool.kind == K::Floor) {
        const int x0 = std::min(m_build_from.x, m_build_to.x), x1 = std::max(m_build_from.x, m_build_to.x);
        const int y0 = std::min(m_build_from.y, m_build_to.y), y1 = std::max(m_build_from.y, m_build_to.y);
        for (int x = x0; x <= x1; ++x) {
            for (int y = y0; y <= y1; ++y) {
                if (!tiles.tile(x, y)) {
                    if (!m_build_erasing && x >= 0 && y >= 0 && x < tiles.width && y < tiles.height) {
                        ghost_tile(bad, m_build_level, x, y, m_build_tool.value);
                        ++bad_count;
                    }
                    continue;
                }
                const std::string there = lot_edit::floor_at(*current, m_build_level, x, y);
                if (m_build_erasing ? there.empty() : there == m_build_tool.value) continue;
                ghost_tile(ghost, m_build_level, x, y, m_build_erasing ? there : m_build_tool.value);
                ++m_build_preview_count;
            }
        }
        meshes = floor_meshes(ghost, 0.02f);
        bad_meshes = floor_meshes(bad, 0.02f);
        depth_bias = 3;
    } else if (m_build_tool.kind == K::WallCovering && m_build_hover_line >= 0 &&
               static_cast<size_t>(m_build_hover_line) < current->wall_graph.lines.size()) {
        // The side under the mouse, as it would look.
        const WallGraph& g = current->wall_graph;
        const auto& line = g.lines[static_cast<size_t>(m_build_hover_line)];
        const WallGraph::Position *pa = nullptr, *pb = nullptr;
        for (const auto& pos : g.positions) {
            if (pos.id == line.from) pa = &pos;
            if (pos.id == line.to) pb = &pos;
        }
        if (pa && pb) {
            const lot_edit::GridPoint a{static_cast<int>(std::lround(pa->x)), static_cast<int>(std::lround(pa->y))};
            const lot_edit::GridPoint b{static_cast<int>(std::lround(pb->x)), static_cast<int>(std::lround(pb->y))};
            const int other = 1 - m_build_hover_side;
            const size_t line_index = static_cast<size_t>(m_build_hover_line);
            const std::string value = m_build_erasing ? std::string(lot_edit::kDefaultWallPattern) : m_build_tool.value;
            if (lot_edit::wall_side_value(*current, line_index, m_build_hover_side) != value &&
                lot_edit::add_walls(ghost, m_build_level, a, b, lot_edit::wall_side_value(*current, line_index, other)) > 0) {
                const int built = lot_edit::find_wall(ghost, m_build_level, a, b);
                if (built >= 0) {
                    lot_edit::paint_wall_side(ghost, static_cast<size_t>(built), m_build_hover_side, value);
                    m_build_preview_count = 1;
                }
            }
        }
        meshes = wall_meshes(ghost);
    }
    const int cost = m_build_erasing && m_build_tool.kind == K::WallCovering ? 0 : m_build_preview_count * m_build_tool.price;
    if (!m_build_erasing && m_lot_funds && *m_lot_funds < cost) {
        m_build_preview_ok = false;
        m_build_why = std::format("that costs {}, and the family has {}", money(cost), money(*m_lot_funds));
    } else if (m_build_tool.kind == K::Terrain && !cursor_ok) {
        if (m_build_tool.value != "water") m_build_why = "walls, fences, floors, the street and the lot's edge hold the ground there";
    } else if (m_build_tool.kind == K::Platform && bad_count > 0) {
        // m_build_why says what's in the way.
    } else if (bad_count > 0 || !cursor_ok) {
        m_build_why = m_build_level > std::max(0, -current->base_floor) ? "nothing holds it up there (red): it needs a wall on the floor below"
                                                                        : "the street and sidewalk (red) are off limits";
    }
    const auto to_model = [&](const std::vector<LotMesh>& parts) {
        Model model;
        model.name = "build_preview";
        for (const LotMesh& g : parts) {
            ModelMesh mesh;
            if (auto shared = m_models.shared_material(g.material)) mesh.material = *shared;
            else if (auto fallback = m_models.shared_material(m_build_tool.kind == K::Floor || m_build_tool.kind == K::Platform ? kFloorFallbackMaterial : kWallFallbackMaterial)) {
                mesh.material = *fallback;
            }
            mesh.material.depth_bias = depth_bias;
            mesh.vertices = g.vertices;
            mesh.indices = g.indices;
            model.meshes.push_back(std::move(mesh));
        }
        return model;
    };
    if (!meshes.empty()) m_build_preview = m_model_renderer.add(to_model(meshes));
    if (!bad_meshes.empty()) m_build_preview_bad = m_model_renderer.add(to_model(bad_meshes));
    if (!cursor_idx.empty()) {
        constexpr float kGreen[3] = {0.35f, 1.0f, 0.4f}, kRed[3] = {1.0f, 0.2f, 0.15f};
        const bool ok = cursor_ok && m_build_preview_ok;
        m_build_cursor = m_model_renderer.add(color_model("build_cursor", std::move(cursor_v), std::move(cursor_idx), ok ? kGreen : kRed, 0.85f, 4));
    }
}

void NeighborhoodView::draw_build_preview(const gfx::Mat4& vp, const gfx::Lighting& light, const std::vector<gfx::PointLight>& lamps)
{
    if (!build_mode()) return;
    update_build_grid();
    std::vector<gfx::ModelInstance> draw;
    if (m_build_grid >= 0) draw.push_back(gfx::ModelInstance{m_build_grid, m_lot_world});
    if (m_build_preview >= 0) {
        gfx::ModelInstance ghost{m_build_preview, m_lot_world};
        // Lit where it will be built; red where it comes down or can't be paid for.
        ghost.highlight = m_build_erasing || !m_build_preview_ok ? -0.8f : 0.35f;
        draw.push_back(ghost);
    }
    // Red walls that can't be built stand with the rest; red floor is drawn
    // over everything after (draw_build_overlay): the street and sidewalk
    // are the neighborhood's and stand above the lot's ground.
    if (m_build_preview_bad >= 0 && m_build_tool.kind != BuildTool::Kind::Floor && m_build_tool.kind != BuildTool::Kind::Platform) {
        gfx::ModelInstance bad{m_build_preview_bad, m_lot_world};
        bad.highlight = -1.0f;
        draw.push_back(bad);
    }
    if (m_build_cursor >= 0) draw.push_back(gfx::ModelInstance{m_build_cursor, m_lot_world});
    if (!draw.empty()) m_model_renderer.draw(vp, draw, light, lamps);
}

bool NeighborhoodView::draw_build_overlay(const gfx::Mat4& vp, const gfx::Lighting& light, const std::vector<gfx::PointLight>& lamps)
{
    if (!build_mode() || m_build_preview_bad < 0 || (m_build_tool.kind != BuildTool::Kind::Floor && m_build_tool.kind != BuildTool::Kind::Platform)) return false;
    gfx::ModelInstance bad{m_build_preview_bad, m_lot_world};
    bad.highlight = -1.0f;
    m_model_renderer.draw(vp, std::vector<gfx::ModelInstance>{bad}, light, lamps);
    return true;
}

std::string NeighborhoodView::build_status() const
{
    if (!build_mode()) return {};
    // A door or window held, or under the hand.
    if (m_buy_held || (!holding_build_tool() && m_buy_hover >= 0)) return buy_status();
    using K = BuildTool::Kind;
    const BuildTool& t = m_build_tool;
    std::string s;
    switch (t.kind) {
    case K::None: s = "Build mode: pick a tool or a covering from the catalog"; break;
    case K::Wall: s = "Wall Tool: drag to build walls, Ctrl-drag to take them down"; break;
    case K::Room: s = "Room Tool: drag out a room, Ctrl-drag to take one down"; break;
    case K::Floor: s = std::format("{}: drag to lay it, Shift-click fills a room, Ctrl takes floor up", t.name); break;
    case K::WallCovering: s = std::format("{}: click a wall, Shift-click does the room, Ctrl-click strips it", t.name); break;
    case K::Fence: s = std::format("{}: drag to build a fence, Ctrl-drag to take fences down", t.name); break;
    case K::Platform:
        s = t.value == "pool" ? std::format("{}: drag out a pool over open ground (it levels it), Ctrl-drag fills it in", t.name)
                              : std::format("{}: drag it out over open ground, Ctrl-drag takes it off", t.name);
        break;
    case K::Roof: s = std::format("{}: drag it out over the walls, Ctrl-drag takes roofs away", t.name); break;
    case K::Paint: s = std::format("{}: drag to paint the ground, Ctrl-drag rubs paint off", t.name); break;
    case K::Terrain:
        s = t.value == "level"    ? std::format("{}: drag over the ground to level it to where the drag starts", t.name)
            : t.value == "smooth" ? std::format("{}: drag over the ground to smooth out its bumps", t.name)
            : t.value == "water"  ? std::format("{}: click a dip in the ground to fill it with a pond, Ctrl-click drains one", t.name)
                                  : std::format("{}: drag over the ground to {} it a step, Ctrl the other way", t.name, t.value);
        break;
    }
    if (m_build_dragging && m_build_preview_count > 0) {
        const int64_t cost = static_cast<int64_t>(m_build_preview_count) * t.price;
        s += m_build_erasing ? std::format("   ({}: refund {})", m_build_preview_count, money(cost))
                             : std::format("   ({}: {})", m_build_preview_count, money(cost));
    }
    if (!m_build_why.empty()) s += "   Can't: " + m_build_why;
    return s + "   Ctrl-Z undo, Ctrl-Y redo";
}

} // namespace genie

namespace genie {

namespace {

std::string lower_name(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}


bool two_tile(std::string_view resource) { return lower_name(resource).find("twotile") != std::string::npos; }

// The modular steps that stand in for each straight staircase where it climbs
// only to a foundation or deck, matched by look.
std::string modular_stair_style(const std::string& straight)
{
    static const std::pair<const char*, const char*> styles[] = {
        {"value", "deck"}, {"quaint", "deckquaint"}, {"designer", "balustrade"},
        {"loft", "loftglass"}, {"club", "loft"}, {"artnouveau", "artnouveau"},
    };
    const std::string n = lower_name(straight);
    for (const auto& [mine, modular] : styles) {
        if (n == std::string("staircasestraight") + mine) return modular;
    }
    return "deck";
}

// The way up a straight staircase (its +y, turned by its yaw) and the tile its
// foot stands on.
struct StairFrame {
    int x = 0, y = 0, dx = 0, dy = 1;
};
StairFrame stair_frame(float x, float y, float yaw)
{
    return {static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::lround(-std::sin(yaw))),
        static_cast<int>(std::lround(std::cos(yaw)))};
}

// Where short step k stands, in the staircase's own space: the pieces face
// back down the flight and reach a quarter tile back from where they stand.
gfx::Mat4 short_step(int k)
{
    return gfx::Mat4::translation(0, -0.5f + 0.25f * static_cast<float>(k), lot_edit::kStepRise * static_cast<float>(k)) *
           gfx::Mat4::rotation_z(3.14159265f);
}

} // namespace

std::vector<NeighborhoodView::OpeningSpot> NeighborhoodView::opening_spots() const
{
    std::vector<OpeningSpot> out;
    if (m_selected < 0) return out;
    const int32_t lot_id = m_lots[static_cast<size_t>(m_selected)].id;
    auto pickables = m_lot_pickables.find(lot_id);
    auto levels = m_lot_levels.find(lot_id);
    if (pickables == m_lot_pickables.end()) return out;
    for (const Pickable& p : pickables->second) {
        // Gates too: they cut no wall, but Sims walk through them.
        if (!is_opening_name(p.resource)) continue;
        if (levels != m_lot_levels.end() && p.offset < levels->second.content_level.size() &&
            levels->second.content_level[p.offset] >= kHiddenLevel) {
            continue;
        }
        out.push_back({p.resource, p.local.m[12], p.local.m[13], p.local.m[14], std::atan2(p.local.m[1], p.local.m[0])});
    }
    return out;
}

bool NeighborhoodView::opening_ok(const BuyHeld& h, std::string& why) const
{
    if (m_selected < 0) return false;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    const auto arch = lot_architecture(lot, error);
    if (!arch) return false;
    // The wall edge behind each tile it takes (two-tile doors reach one
    // tile along their +x).
    const float yaw = static_cast<float>(h.quarter) * 3.14159265f / 2;
    const int bx = static_cast<int>(std::lround(std::sin(yaw))), by = static_cast<int>(std::lround(-std::cos(yaw)));
    const int ax = static_cast<int>(std::lround(std::cos(yaw))), ay = static_cast<int>(std::lround(std::sin(yaw)));
    auto edge = [&](int tx, int ty) -> std::pair<lot_edit::GridPoint, lot_edit::GridPoint> {
        if (by < 0) return {{tx, ty}, {tx + 1, ty}};
        if (by > 0) return {{tx, ty + 1}, {tx + 1, ty + 1}};
        if (bx > 0) return {{tx + 1, ty}, {tx + 1, ty + 1}};
        return {{tx, ty}, {tx, ty + 1}};
    };
    const int reach = two_tile(h.resource) ? 1 : 0;
    const int tx0 = static_cast<int>(std::floor(h.x)), ty0 = static_cast<int>(std::floor(h.y));
    std::set<std::pair<int, int>> mine; // the wall edges it takes, by their lower corner and direction
    for (int k = 0; k <= reach; ++k) {
        const auto [a, b] = edge(tx0 + k * ax, ty0 + k * ay);
        const int line = lot_edit::find_wall(*arch, h.level, a, b);
        if (line < 0) {
            why = "it needs a wall to go in";
            return false;
        }
        if (wall_line_type(*arch, static_cast<size_t>(line)) != WallLayer::Normal) {
            why = "it only goes in a plain wall";
            return false;
        }
        mine.insert({std::min(a.x, b.x) * 2 + (a.x == b.x ? 1 : 0), std::min(a.y, b.y)});
    }
    // No other door or window in those walls.
    for (const OpeningSpot& o : opening_spots()) {
        if (h.from_lot && std::abs(o.x - h.x) < 0.01f && std::abs(o.y - h.y) < 0.01f) continue;
        const float oyaw = o.yaw;
        const int obx = static_cast<int>(std::lround(std::sin(oyaw))), oby = static_cast<int>(std::lround(-std::cos(oyaw)));
        const int oax = static_cast<int>(std::lround(std::cos(oyaw))), oay = static_cast<int>(std::lround(std::sin(oyaw)));
        if (std::abs(std::abs(std::sin(oyaw)) - std::abs(std::cos(oyaw))) < 0.2f) continue; // diagonal
        if (std::abs(o.z - h.z) > 1.0f) continue;
        for (int k = 0; k <= (two_tile(o.resource) ? 1 : 0); ++k) {
            const int tx = static_cast<int>(std::floor(o.x)) + k * oax, ty = static_cast<int>(std::floor(o.y)) + k * oay;
            lot_edit::GridPoint a, b;
            if (oby < 0) a = {tx, ty}, b = {tx + 1, ty};
            else if (oby > 0) a = {tx, ty + 1}, b = {tx + 1, ty + 1};
            else if (obx > 0) a = {tx + 1, ty}, b = {tx + 1, ty + 1};
            else a = {tx, ty}, b = {tx, ty + 1};
            if (mine.contains({std::min(a.x, b.x) * 2 + (a.x == b.x ? 1 : 0), std::min(a.y, b.y)})) {
                why = "a door or window is already there";
                return false;
            }
        }
    }
    return true;
}

GroundPaint NeighborhoodView::own_ground_paint(const LotRecord& lot) const
{
    GroundPaint out;
    std::string error;
    if (!lot.package) return out;
    if (auto ground = LotGround::load(*lot.package, error)) {
        out.textures = ground->textures.paints;
        out.mask_width = ground->mask_width;
        out.mask_height = ground->mask_height;
        out.masks = std::move(ground->masks);
    }
    return out;
}

std::vector<float> NeighborhoodView::own_ground_water(const LotRecord& lot) const
{
    if (auto it = m_own_water.find(lot.id); it != m_own_water.end()) return it->second;
    std::vector<float> out;
    std::string error;
    if (lot.package) {
        if (auto ground = LotGround::load(*lot.package, error); ground && ground->water.element_size == 4) {
            fit_new_lot_ground(lot.id, *ground);
            out.resize(ground->water.data.size() / 4);
            std::memcpy(out.data(), ground->water.data.data(), out.size() * 4);
        }
    }
    return m_own_water[lot.id] = out;
}

void NeighborhoodView::preview_paint_stroke()
{
    if (m_selected < 0 || m_paint_stroke.empty()) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    auto trial = lot_architecture(lot, error);
    if (!trial) return;
    lot_edit::paint_ground(*trial, trial->painted ? *trial->painted : own_ground_paint(lot), m_build_tool.value, m_paint_stroke, m_build_erasing,
        m_brush_radius);
    const GroundPaint& g = *trial->painted;
    // Only the coverage changes, unless the stroke brings a paint the ground hadn't.
    if (!m_lot_terrain.update_masks(g.mask_width, g.mask_height, g.masks)) load_lot_ground(lot, &g);
}

bool NeighborhoodView::is_pool_part(const std::string& resource)
{
    const std::string n = lower_name(resource);
    return n.starts_with("poolladder") || n.starts_with("pooldivingboard");
}

bool NeighborhoodView::pool_part_ok(const BuyHeld& h, std::string& why) const
{
    if (m_selected < 0) return false;
    std::string error;
    const auto arch = lot_architecture(m_lots[static_cast<size_t>(m_selected)], error);
    if (!arch) return false;
    // Its front (+y, turned by its yaw) reaches out over the water.
    const StairFrame f = stair_frame(h.x, h.y, static_cast<float>(h.quarter) * 3.14159265f / 2);
    const int reach = lower_name(h.resource).starts_with("pooldivingboard") ? 2 : 1;
    if (h.level != std::max(0, -arch->base_floor) || lot_edit::pool_tile(*arch, f.x, f.y)) {
        why = "it goes on the ground by a pool's edge";
        return false;
    }
    for (int k = 1; k <= reach; ++k) {
        if (!lot_edit::pool_tile(*arch, f.x + k * f.dx, f.y + k * f.dy)) {
            why = reach > 1 ? "it needs two tiles of pool in front of it (turn it to face the water)"
                            : "it needs the pool in front of it (turn it to face the water)";
            return false;
        }
    }
    return true;
}

bool NeighborhoodView::held_stairs_short(const BuyHeld& h) const
{
    if (m_selected < 0) return false;
    std::string error;
    const auto arch = lot_architecture(m_lots[static_cast<size_t>(m_selected)], error);
    const StairFrame f = stair_frame(h.x, h.y, static_cast<float>(h.quarter) * 3.14159265f / 2);
    return arch && lot_edit::short_stairs_at(*arch, h.level, f.x, f.y, f.dx, f.dy);
}

int NeighborhoodView::short_stairs_model(const std::string& resource)
{
    const std::string style = modular_stair_style(resource);
    if (auto it = m_short_stair_models.find(style); it != m_short_stair_models.end()) return it->second;
    // One tile wide, so railed both sides: the bottom step, two between and the top.
    const std::string base = "staircasemodular" + style + "railing";
    const char* pieces[lot_edit::kShortSteps] = {"end", "", "", "top"};
    std::vector<gfx::ModelInstance> steps;
    for (int k = 0; k < lot_edit::kShortSteps; ++k) {
        const int id = model_id(base + pieces[k] + "_cres");
        if (id >= 0) steps.push_back({id, short_step(k)});
    }
    const int id = steps.size() == static_cast<size_t>(lot_edit::kShortSteps) ? m_model_renderer.add_merged(steps) : -1;
    if (id < 0) log::warn("Build mode: no short steps for {} ({})", resource, base);
    m_short_stair_models[style] = id;
    return id;
}

bool NeighborhoodView::stairs_ok(const BuyHeld& h, std::string& why) const
{
    // A straight flight climbs four tiles along its own +y (turned by its
    // yaw), from the tile before its first step to the one after its last.
    const float yaw = static_cast<float>(h.quarter) * 3.14159265f / 2;
    const int dx = static_cast<int>(std::lround(-std::sin(yaw))), dy = static_cast<int>(std::lround(std::cos(yaw)));
    const int x0 = static_cast<int>(std::floor(h.x)), y0 = static_cast<int>(std::floor(h.y));
    const int up = h.level + 1;
    if (held_stairs_short(h)) {
        // Up to a foundation or deck: one tile of steps.
        auto inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < m_buy_floor.width() && y < m_buy_floor.height(); };
        if (!inside(x0 - dx, y0 - dy) || !m_buy_floor.walkable(h.level, x0 - dx, y0 - dy)) {
            why = "the bottom step needs floor in front of it";
            return false;
        }
        if (m_buy_floor.wall_between(h.level, x0 - dx, y0 - dy, dx, dy)) {
            why = "a wall is in the way of the steps";
            return false;
        }
        if (up >= m_buy_floor.levels() || !m_buy_floor.walkable(up, x0 + dx, y0 + dy)) {
            why = "the top step needs floor on the foundation or deck";
            return false;
        }
        if (m_buy_floor.wall_between(up, x0, y0, dx, dy)) {
            why = "a wall on the foundation or deck is in the way at the top";
            return false;
        }
        return true;
    }
    if (up >= m_buy_floor.levels()) {
        why = "there's no floor above for it to reach (Page Up adds a level)";
        return false;
    }
    auto inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < m_buy_floor.width() && y < m_buy_floor.height(); };
    const int fx = x0 - dx, fy = y0 - dy, tx = x0 + 4 * dx, ty = y0 + 4 * dy;
    if (!inside(fx, fy) || !m_buy_floor.walkable(h.level, fx, fy)) {
        why = "the bottom step needs floor in front of it";
        return false;
    }
    if (!inside(tx, ty) || !m_buy_floor.walkable(up, tx, ty)) {
        why = "the top step needs a floor upstairs to land on";
        return false;
    }
    for (int k = 0; k < 4; ++k) {
        if (m_buy_floor.wall_between(h.level, x0 + (k - 1) * dx, y0 + (k - 1) * dy, dx, dy)) {
            why = "a wall is in the way of the steps";
            return false;
        }
    }
    if (m_buy_floor.wall_between(up, x0 + 3 * dx, y0 + 3 * dy, dx, dy)) {
        why = "a wall upstairs is in the way at the top";
        return false;
    }
    return true;
}

void NeighborhoodView::rebuild_fences(const LotRecord& lot, LotLevels& levels, std::vector<gfx::ModelInstance>& contents, const gfx::Mat4& world)
{
    std::string error;
    const auto arch = lot_architecture(lot, error);
    if (!arch) return;
    if (!m_fence_styles_loaded) {
        m_fence_styles = load_fence_styles(m_resources);
        m_fence_styles_loaded = true;
    }
    // The lot's own posts where their fences still stand, and posts at the
    // ends of fences built since.
    std::unordered_map<int32_t, const WallGraph::Position*> corners;
    for (const auto& p : arch->wall_graph.positions) corners[p.id] = &p;
    struct End {
        int32_t level;
        float x, y;
        uint32_t guid;
    };
    std::vector<End> ends;
    for (size_t l = 0; l < arch->wall_graph.lines.size(); ++l) {
        const uint32_t type = static_cast<uint32_t>(wall_line_type(*arch, l));
        if (type <= 255) continue;
        const WallGraph::Line& line = arch->wall_graph.lines[l];
        for (int32_t id : {line.from, line.to}) {
            auto c = corners.find(id);
            if (c != corners.end()) ends.push_back({c->second->level, c->second->x, c->second->y, type});
        }
    }
    auto at = [](const auto& a, const auto& b) { return a.level == b.level && std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f; };
    std::vector<FencePost> posts;
    if (lot.package) {
        for (const FencePost& p : load_fence_posts(*lot.package)) {
            if (std::any_of(ends.begin(), ends.end(), [&](const End& e) { return at(e, p); })) posts.push_back(p);
        }
    }
    for (const End& e : ends) {
        if (std::none_of(posts.begin(), posts.end(), [&](const FencePost& p) { return at(e, p); })) posts.push_back({e.level, e.x, e.y, e.guid});
    }
    // Gates take the place of their fence's rail.
    std::vector<FenceGap> gaps;
    if (auto pickables = m_lot_pickables.find(lot.id); pickables != m_lot_pickables.end()) {
        for (const Pickable& p : pickables->second) {
            if (!is_gate_name(p.resource)) continue;
            if (p.offset < levels.content_level.size() && levels.content_level[p.offset] >= (1 << 20)) continue;
            const float yaw = std::atan2(p.local.m[1], p.local.m[0]), s = std::sin(yaw), c = std::cos(yaw);
            const int reach = lower_name(p.resource).find("twotile") != std::string::npos ? 1 : 0;
            for (int k = 0; k <= reach; ++k) gaps.push_back({p.local.m[12] + k * c + s / 2, p.local.m[13] + k * s - c / 2, p.local.m[14]});
        }
    }
    auto& slots = m_lot_fence_slots[lot.id];
    size_t next = 0;
    const Array3D& elev = arch->elevation;
    for (const FencePiece& piece : build_fences(*arch, posts, m_fence_styles, gaps)) {
        const int id = model_id(piece.model + "_cres");
        if (id < 0) continue;
        gfx::Mat4 local;
        std::copy(piece.transform, piece.transform + 16, local.m);
        const gfx::ModelInstance instance{id, world * local};
        size_t content = 0;
        if (next < slots.size()) {
            content = slots[next++];
            if (content < contents.size()) contents[content] = instance;
        } else {
            // A new instance after the lot's others (before the plumbob).
            content = contents.size();
            contents.push_back(instance);
            if (m_lot_contents_start > 0) {
                const size_t where = std::min(m_lot_contents_start + content, m_instances.size());
                m_instances.insert(m_instances.begin() + static_cast<std::ptrdiff_t>(where), instance);
                if (m_plumbob_instance != SIZE_MAX && m_plumbob_instance >= where) ++m_plumbob_instance;
            }
            slots.push_back(content);
            ++next;
        }
        if (m_lot_contents_start > 0 && m_lot_contents_start + content < m_instances.size()) m_instances[m_lot_contents_start + content] = instance;
        if (levels.content_level.size() < contents.size()) levels.content_level.resize(contents.size(), -1);
        if (levels.content_spots.size() < contents.size()) levels.content_spots.resize(contents.size());
        int level = 0;
        if (elev.depth > 0) {
            const int cx = std::clamp(static_cast<int>(local.m[12]), 0, elev.width - 1), cy = std::clamp(static_cast<int>(local.m[13]), 0, elev.height - 1);
            for (int l = 0; l < elev.depth; ++l) {
                if (elev.f32(l, cx, cy) <= local.m[14] + 0.1f) level = l;
            }
        }
        levels.content_level[content] = level;
    }
    // Slots left over show nothing.
    for (size_t k = next; k < slots.size(); ++k) {
        if (slots[k] < contents.size()) contents[slots[k]].model = -1;
        if (m_lot_contents_start > 0 && m_lot_contents_start + slots[k] < m_instances.size()) m_instances[m_lot_contents_start + slots[k]].model = -1;
    }
}

void NeighborhoodView::sync_stairs()
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto pickables = m_lot_pickables.find(lot.id);
    auto levels = m_lot_levels.find(lot.id);
    if (pickables == m_lot_pickables.end() || levels == m_lot_levels.end()) return;
    struct Placed {
        LotWalkMap::StairPiece piece;
        int level = 0;
    };
    std::string arch_error;
    const auto arch = lot_architecture(lot, arch_error);
    std::vector<Placed> now;
    for (const Pickable& p : pickables->second) {
        const std::string name = lower_name(p.resource);
        if (name.find("staircase") == std::string::npos) continue;
        const int level = p.offset < levels->second.content_level.size() ? levels->second.content_level[p.offset] : 0;
        if (level >= kHiddenLevel) continue;
        const bool straight = name.find("staircasestraight") != std::string::npos;
        const float yaw = straight ? std::atan2(p.local.m[1], p.local.m[0]) : 0.0f;
        if (straight) {
            // Up to a foundation or deck it's a short flight of modular
            // steps, climbed as the game's own are.
            const StairFrame f = stair_frame(p.local.m[12], p.local.m[13], yaw);
            const bool short_flight = arch && lot_edit::short_stairs_at(*arch, level, f.x, f.y, f.dx, f.dy);
            const int model = short_flight ? short_stairs_model(p.resource) : model_id(p.resource + "_cres");
            if (auto c = m_lot_contents.find(lot.id); c != m_lot_contents.end() && p.offset < c->second.size()) c->second[p.offset].model = model;
            if (m_lot_contents_start + p.offset < m_instances.size()) m_instances[m_lot_contents_start + p.offset].model = model;
            if (short_flight) {
                for (int k = 0; k < lot_edit::kShortSteps; ++k) {
                    const float along = -0.5f + 0.25f * static_cast<float>(k);
                    now.push_back({{f.x + 0.5f + f.dx * along, f.y + 0.5f + f.dy * along, p.local.m[14] + lot_edit::kStepRise * static_cast<float>(k), false, 0.0f},
                        level});
                }
                continue;
            }
        }
        now.push_back({{p.local.m[12], p.local.m[13], p.local.m[14], straight, yaw}, level});
    }
    auto same = [](const LotWalkMap::StairPiece& a, const LotWalkMap::StairPiece& b) {
        return a.straight == b.straight && std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f && std::abs(a.z - b.z) < 0.01f &&
               std::abs(std::remainder(a.yaw - b.yaw, 2 * 3.14159265f)) < 0.01f;
    };
    auto& stairs = m_lot_walk_inputs[lot.id].stairs;
    std::vector<Placed> came;
    for (const Placed& p : now) {
        if (std::none_of(stairs.begin(), stairs.end(), [&](const auto& s) { return same(s, p.piece); })) came.push_back(p);
    }
    const bool gone = std::any_of(stairs.begin(), stairs.end(), [&](const auto& s) {
        return std::none_of(now.begin(), now.end(), [&](const Placed& p) { return same(s, p.piece); });
    });
    if (came.empty() && !gone) return;
    stairs.clear();
    for (const Placed& p : now) stairs.push_back(p.piece);
    // The floor over new steps is cut away, as the game does, so Sims
    // climb through it.
    size_t cut = 0;
    std::string error;
    if (auto edited = lot_architecture(lot, error)) {
        for (const Placed& p : came) {
            if (!p.piece.straight) continue;
            const int dx = static_cast<int>(std::lround(-std::sin(p.piece.yaw))), dy = static_cast<int>(std::lround(std::cos(p.piece.yaw)));
            const int x0 = static_cast<int>(std::floor(p.piece.x)), y0 = static_cast<int>(std::floor(p.piece.y));
            if (p.level + 1 >= edited->floor_patterns.depth) continue;
            for (int k = 0; k < 4; ++k) {
                const int x = x0 + k * dx, y = y0 + k * dy;
                cut += lot_edit::paint_floor(*edited, p.level + 1, x, y, x, y, "");
            }
        }
        if (cut > 0) m_edited_arch[lot.id] = std::move(*edited);
    }
    log::info("Lot {}: {} flights of stairs ({} new); {} floor tiles over them cut away", lot.id, stairs.size(), came.size(), cut);
    rebuild_architecture(nullptr);
}

void NeighborhoodView::sync_openings()
{
    if (m_selected < 0) return;
    sync_stairs();
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto known = m_opening_spots.find(lot.id);
    std::vector<OpeningSpot> now = opening_spots();
    if (known == m_opening_spots.end()) {
        m_opening_spots[lot.id] = std::move(now);
        return;
    }
    if (known->second == now) return;
    // What went and what came.
    std::vector<OpeningSpot> gone = known->second, came;
    for (const OpeningSpot& o : now) {
        auto it = std::find(gone.begin(), gone.end(), o);
        if (it != gone.end()) gone.erase(it);
        else came.push_back(o);
    }
    known->second = std::move(now);

    auto holes_of = [&](const OpeningSpot& o) {
        std::vector<WallOpening> out;
        if (is_gate_name(o.resource)) return out; // in a fence, not a wall
        const std::string key = lower_name(o.resource);
        auto it = m_opening_shapes.find(key);
        if (it == m_opening_shapes.end()) {
            std::string error;
            std::optional<OpeningShape> shape;
            if (auto model = m_models.load(o.resource + "_cres", error)) shape = measure_opening(*model, key.starts_with("door"));
            it = m_opening_shapes.emplace(key, std::move(shape)).first;
        }
        if (!it->second) return out;
        LotObject object;
        object.resource = o.resource;
        object.position[0] = o.x, object.position[1] = o.y, object.position[2] = o.z;
        object.rotation[2] = std::sin(o.yaw / 2), object.rotation[3] = std::cos(o.yaw / 2);
        add_openings(object, SIZE_MAX, *it->second, out);
        return out;
    };
    // A door or gate joins the tile it stands on to the one across its wall.
    auto doorways_of = [&](const OpeningSpot& o) {
        std::vector<LotWalkMap::Passage> out;
        if (lower_name(o.resource).starts_with("window")) return out;
        const float s = std::sin(o.yaw), c = std::cos(o.yaw);
        for (int k = 0; k <= (two_tile(o.resource) ? 1 : 0); ++k) {
            const float hx = o.x + k * c, hy = o.y + k * s;
            out.push_back({o.z, static_cast<int>(std::floor(hx)), static_cast<int>(std::floor(hy)), static_cast<int>(std::floor(hx + s)),
                static_cast<int>(std::floor(hy - c))});
        }
        return out;
    };
    auto same = [](const LotWalkMap::Passage& a, const LotWalkMap::Passage& b) {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1 && std::abs(a.z - b.z) < 0.01f;
    };
    auto& openings = m_lot_openings[lot.id];
    auto& passages = m_lot_walk_inputs[lot.id].passages;
    for (const OpeningSpot& o : gone) {
        for (const WallOpening& hole : holes_of(o)) {
            std::erase_if(openings, [&](const WallOpening& w) { return openings_overlap(w, hole); });
        }
        for (const auto& p : doorways_of(o)) {
            auto it = std::find_if(passages.begin(), passages.end(), [&](const auto& q) { return same(p, q); });
            if (it != passages.end()) passages.erase(it);
        }
    }
    for (const OpeningSpot& o : came) {
        for (const WallOpening& hole : holes_of(o)) openings.push_back(hole);
        for (const auto& p : doorways_of(o)) passages.push_back(p);
    }
    // Doors swing open as Sims come through, as the lot's own do.
    auto& doors = m_lot_doors[lot.id];
    for (const OpeningSpot& o : gone) {
        std::erase_if(doors, [&](const Door& d) {
            return d.resource == o.resource && std::abs(d.x - o.x) < 0.01f && std::abs(d.y - o.y) < 0.01f && std::abs(d.z - o.z) < 0.01f;
        });
    }
    if (auto pickables = m_lot_pickables.find(lot.id); pickables != m_lot_pickables.end()) {
        for (const OpeningSpot& o : came) {
            if (!swings_open(o.resource)) continue;
            for (const Pickable& p : pickables->second) {
                if (p.resource != o.resource || std::abs(p.local.m[12] - o.x) > 0.01f || std::abs(p.local.m[13] - o.y) > 0.01f) continue;
                doors.push_back({p.offset, o.resource, o.x, o.y, o.z, o.yaw, two_tile(o.resource), 0});
                break;
            }
        }
    }
    log::info("Lot {}: {} doors and windows gone, {} put in; walls cut again", lot.id, gone.size(), came.size());
    rebuild_architecture(nullptr);
    // A new one shows only while its wall stands up to its top (walls down
    // and cutaway hide it with the wall).
    std::string error;
    const auto arch = lot_architecture(lot, error);
    auto pickables = m_lot_pickables.find(lot.id);
    auto levels = m_lot_levels.find(lot.id);
    if (!arch || pickables == m_lot_pickables.end() || levels == m_lot_levels.end()) return;
    const Array3D& elev = arch->elevation;
    for (const OpeningSpot& o : came) {
        for (const Pickable& p : pickables->second) {
            if (p.resource != o.resource || std::abs(p.local.m[12] - o.x) > 0.01f || std::abs(p.local.m[13] - o.y) > 0.01f) continue;
            auto& spots = levels->second.content_spots;
            if (spots.size() <= p.offset) spots.resize(p.offset + 1);
            spots[p.offset].clear();
            for (const WallOpening& hole : holes_of(o)) {
                const float mx = (hole.a[0] + hole.b[0]) / 2, my = (hole.a[1] + hole.b[1]) / 2;
                float t = 0;
                const int line = wall_line_through(*arch, mx, my, (hole.z0 + hole.z1) / 2, t);
                if (line < 0 || elev.depth == 0) continue;
                const int level = std::clamp(wall_line_level(*arch, static_cast<size_t>(line)), 0, elev.depth - 1);
                const float floor = elev.f32(level, std::clamp(static_cast<int>(mx), 0, elev.width - 1), std::clamp(static_cast<int>(my), 0, elev.height - 1));
                spots[p.offset].push_back({line, t, std::min(hole.z1 - floor - 0.1f, kWallHeight - 0.2f)});
            }
        }
    }
    show_lot_view();
}

} // namespace genie
