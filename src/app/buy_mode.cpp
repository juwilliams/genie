// Buy mode on an open lot: picking an object from the catalog and putting it
// down, turning it, moving what's already on the lot with the hand, and
// selling it back. Time stands still while Buy mode is open, as in the game.
//
// Objects bought here join the lot's contents (drawn, clicked for their pie
// menus, walked around); objects sold are hidden and dropped from what Sims
// walk around. Changes last while genie runs: the lot file isn't written yet.

#include "app/neighborhood_view.h"

#include "content/lot_architecture.h"
#include "content/lot_openings.h"
#include "core/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <set>

namespace genie {

namespace {

constexpr float kPi = 3.14159265f;
// A sold object stays among the lot's contents, on a floor never looked at.
constexpr int kSoldLevel = 1 << 20;

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The quarter turn (0-3) of an object's yaw.
int quarter_of(float yaw)
{
    return static_cast<int>(std::lround(yaw / (kPi / 2))) & 3;
}

gfx::Mat4 placement(float x, float y, float z, int quarter)
{
    return gfx::Mat4::translation(x, y, z) * gfx::Mat4::rotation_z(static_cast<float>(quarter) * kPi / 2);
}

} // namespace

void NeighborhoodView::buy_sound(const char* name)
{
    // The game's own Buy mode sounds (ui_object_buy, _plop, _pickup, _rotate,
    // _sell, and ui_error for a spot it can't go).
    if (m_sound_player) m_sound_player(name, 1.0f, 0.0f);
}

int NeighborhoodView::buy_grid_model(bool ok)
{
    // One tile's mark, lying on the floor: a faint fill and a brighter rim,
    // white where the object can go and red where it can't.
    int& id = ok ? m_buy_grid_ok : m_buy_grid_bad;
    if (id >= 0) return id;
    Model m;
    m.name = ok ? "buy_grid_ok" : "buy_grid_bad";
    auto material = [&](float alpha) {
        ModelMaterial mt;
        mt.lighting = false;
        mt.blend = ModelMaterial::Blend::Alpha;
        mt.depth_bias = 3;
        mt.alpha_multiplier = alpha;
        if (ok) mt.diffuse[0] = 0.85f, mt.diffuse[1] = 0.95f, mt.diffuse[2] = 1.0f;
        else mt.diffuse[0] = 1.0f, mt.diffuse[1] = 0.12f, mt.diffuse[2] = 0.08f;
        return mt;
    };
    auto quad = [](ModelMesh& mesh, float x0, float y0, float x1, float y1) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size() / 8);
        for (const auto& [x, y] : {std::pair{x0, y0}, std::pair{x1, y0}, std::pair{x1, y1}, std::pair{x0, y1}}) {
            mesh.vertices.insert(mesh.vertices.end(), {x, y, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f});
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    };
    ModelMesh fill, rim;
    fill.part = "fill";
    fill.material = material(ok ? 0.18f : 0.3f);
    quad(fill, 0.04f, 0.04f, 0.96f, 0.96f);
    rim.part = "rim";
    rim.material = material(0.85f);
    constexpr float a = 0.02f, b = 0.07f; // the rim's inner and outer edges, in from the tile's
    quad(rim, a, a, 1 - a, b);
    quad(rim, a, 1 - b, 1 - a, 1 - a);
    quad(rim, a, b, b, 1 - b);
    quad(rim, 1 - b, b, 1 - a, 1 - b);
    m.meshes.push_back(std::move(fill));
    m.meshes.push_back(std::move(rim));
    m.bounds_max[0] = m.bounds_max[1] = 1;
    id = m_model_renderer.add(m);
    return id;
}

bool NeighborhoodView::buy_mode() const
{
    return m_buy_mode && m_selected >= 0;
}

void NeighborhoodView::set_buy_mode(bool on)
{
    on = on && m_selected >= 0 && m_lot_contents_start > 0;
    if (on == m_buy_mode) return;
    m_buy_mode = on;
    set_buy_hover(-1);
    if (on) {
        // Time stops while shopping; the speed it ran at comes back after.
        m_buy_resume_speed = m_clock.speed();
        m_clock.set_speed(0);
        m_pie.reset();
        // Where floors are, without the objects on them.
        std::string error;
        const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
        auto arch = lot_architecture(lot, error);
        const auto inputs = m_lot_walk_inputs.find(lot.id);
        m_buy_floor = !arch ? LotWalkMap{}
            : inputs == m_lot_walk_inputs.end() ? LotWalkMap(*arch, {}, {})
                                                : LotWalkMap(*arch, {}, inputs->second.passages, inputs->second.stairs);
        m_buy_session.clear();
        log::info("Buy mode: lot {}, {}", lot.id, m_lot_funds ? std::format("§{} to spend", *m_lot_funds) : std::string("no family funds"));
    } else {
        cancel_purchase();
        m_clock.set_speed(m_buy_resume_speed);
        m_buy_session.clear();
    }
}

bool NeighborhoodView::holding_purchase() const
{
    return m_buy_held.has_value();
}

bool NeighborhoodView::hold_purchase(const BuyItem& item)
{
    // Build mode places its objects (doors, windows, columns...) the same way.
    if (!(buy_mode() || build_mode()) || item.kind != BuyItem::Kind::Object || item.model.empty()) return false;
    cancel_purchase();
    if (m_lot_funds && *m_lot_funds < item.price) {
        log::info("Can't afford {} (§{}, §{} to spend)", item.name, item.price, *m_lot_funds);
        return false;
    }
    int id = model_id(item.model + "_cres");
    if (id >= 0) {
        // Without the shadows it would cast on walls beside it (it stands
        // out in the open until it's put down).
        std::string error;
        if (auto model = m_models.load(item.model + "_cres", error)) {
            size_t shadows = 0;
            for (const ModelMesh& mesh : model->meshes) shadows += lower(mesh.part).find("wallshadow") != std::string::npos ? 1 : 0;
            if (shadows > 0) {
                const int variant = model_variant(item.model + "_cres", std::vector<bool>(shadows, false));
                if (variant >= 0) id = variant;
            }
        }
    }
    if (id < 0) {
        log::warn("Buy mode: no model for {} ({})", item.name, item.model);
        return false;
    }
    BuyHeld h;
    h.from_lot = false;
    h.guid = item.guid;
    h.name = item.name;
    h.resource = item.model;
    h.model = id;
    h.price = item.price;
    h.heights = object_heights(item.guid);
    // Turned to face the camera, as the game hands it over.
    // (Its front is its +Y; the scene is mirrored on its way to the camera.)
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 eye = m_rig.camera().eye(), target = m_rig.camera().target;
    const gfx::Vec3 e = to_lot.project({eye.x, eye.y, -eye.z}), t = to_lot.project({target.x, target.y, -target.z});
    h.quarter = quarter_of(std::atan2(e.y - t.y, e.x - t.x) - kPi / 2);
    set_up_held(h);
    m_buy_held = std::move(h);
    update_purchase();
    return true;
}

void NeighborhoodView::set_up_held(BuyHeld& h)
{
    h.footprint = footprint_of(h.resource + "_cres");
    // Its outline on the plan: the floor footprint, or the whole model.
    std::array<float, 6> bb{-0.45f, -0.45f, 0, 0.45f, 0.45f, 1};
    if (auto b = m_model_bounds.find(h.model); b != m_model_bounds.end()) bb = b->second;
    h.outline = h.footprint ? *h.footprint : std::array<float, 4>{bb[0], bb[1], bb[3], bb[4]};
    // Nothing of it near the floor: it hangs on a wall.
    h.on_wall = !h.footprint && bb[2] > 0.3f && bb[5] > bb[2];
    // Doors, windows and arches stand in a wall.
    if (is_opening_name(h.resource)) h.on_wall = true;
}

void NeighborhoodView::cancel_purchase()
{
    if (!m_buy_held) return;
    // What was picked up from the lot goes back where it was.
    if (m_buy_held->from_lot) {
        show_lot_object(m_buy_held->pickable, true);
        for (const auto& [k, at] : m_buy_held->carried) show_lot_object(k, true);
    }
    m_buy_held.reset();
    m_buy_rotating = false;
    sync_openings();
}

bool NeighborhoodView::object_in_use(size_t pickable) const
{
    for (const Walker& w : m_walkers) {
        if (w.activity && w.activity->object == pickable) return true;
        if (w.pending_tree && w.pending_object == pickable) return true;
        if (w.queued && !w.queued->walk && w.queued->object == pickable) return true;
        for (const Walker::Queued& q : w.later) {
            if (!q.walk && q.object == pickable) return true;
        }
    }
    return false;
}

void NeighborhoodView::show_lot_object(size_t pickable, bool shown)
{
    if (m_selected < 0) return;
    const int32_t id = m_lots[static_cast<size_t>(m_selected)].id;
    auto& pickables = m_lot_pickables[id];
    auto levels = m_lot_levels.find(id);
    if (pickable >= pickables.size() || levels == m_lot_levels.end()) return;
    const size_t offset = pickables[pickable].offset;
    auto& content_level = levels->second.content_level;
    if (offset >= content_level.size()) content_level.resize(offset + 1, -1);
    if (shown) {
        content_level[offset] = m_buy_floor.levels() > 0
            ? m_buy_floor.level_at(pickables[pickable].local.m[12], pickables[pickable].local.m[13], pickables[pickable].local.m[14])
            : -1;
    } else {
        content_level[offset] = kSoldLevel;
    }
    show_lot_view();
}

int NeighborhoodView::cursor_floor(float nx, float ny, int level, float& x, float& y) const
{
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    if (std::abs(b.z - a.z) < 1e-6f || m_buy_floor.levels() == 0) return -1;
    level = std::clamp(level, m_buy_floor.ground_level(), m_buy_floor.levels() - 1);
    // Where the ray first passes down through the floor: walked across the
    // lot in short steps, each crossing narrowed down. (Solving for one floor
    // height at a time jumps about where heights change, on hills or at a
    // foundation's edge, and can end up in the air.) Upstairs, open air
    // counts only when the ray meets no real floor, so a foundation's top is
    // found under the level's empty plane in front of it.
    const bool upstairs = level > m_buy_floor.ground_level();
    auto under = [&](float s) {
        const float qx = a.x + (b.x - a.x) * s, qy = a.y + (b.y - a.y) * s;
        return a.z + (b.z - a.z) * s <= m_buy_floor.floor_height(level, qx, qy);
    };
    float lo = 0, hi = 1; // the part of the ray over the lot
    const float bounds[2][2] = {{0, static_cast<float>(m_buy_floor.width())}, {0, static_cast<float>(m_buy_floor.height())}};
    const float from[2] = {a.x, a.y}, step[2] = {b.x - a.x, b.y - a.y};
    for (int axis = 0; axis < 2; ++axis) {
        if (std::abs(step[axis]) < 1e-9f) {
            if (from[axis] < bounds[axis][0] || from[axis] > bounds[axis][1]) hi = -1;
            continue;
        }
        float t0 = (bounds[axis][0] - from[axis]) / step[axis], t1 = (bounds[axis][1] - from[axis]) / step[axis];
        if (t0 > t1) std::swap(t0, t1);
        lo = std::max(lo, t0);
        hi = std::min(hi, t1);
    }
    if (lo < hi) {
        const float flat = std::hypot(step[0], step[1]) * (hi - lo);
        const int samples = std::clamp(static_cast<int>(std::ceil(flat / 0.05f)), 1, 20000);
        std::optional<float> first; // the first crossing, wherever it is
        float prev = lo;
        bool was_under = under(lo);
        if (was_under) first = lo;
        for (int i = 1; i <= samples; ++i) {
            const float s = lo + (hi - lo) * static_cast<float>(i) / static_cast<float>(samples);
            const bool now_under = under(s);
            if (now_under && !was_under) {
                float above = prev, in = s;
                for (int k = 0; k < 20; ++k) {
                    const float mid = (above + in) / 2;
                    (under(mid) ? in : above) = mid;
                }
                if (!first) first = in;
                const float hx = a.x + (b.x - a.x) * in, hy = a.y + (b.y - a.y) * in;
                const bool real = m_buy_floor.walkable(level, static_cast<int>(std::floor(hx)), static_cast<int>(std::floor(hy)));
                if (!upstairs || real) {
                    first = in;
                    break;
                }
            }
            was_under = now_under;
            prev = s;
        }
        if (first) {
            x = a.x + (b.x - a.x) * *first;
            y = a.y + (b.y - a.y) * *first;
            return level;
        }
    }
    float px = (a.x + b.x) / 2, py = (a.y + b.y) / 2, t = -1;
    for (int k = 0; k < 3; ++k) {
        const float z = m_buy_floor.floor_height(level, px, py);
        t = (z - a.z) / (b.z - a.z);
        px = a.x + (b.x - a.x) * t;
        py = a.y + (b.y - a.y) * t;
    }
    if (t < 0 || t > 1) return -1;
    x = px;
    y = py;
    return level;
}

bool NeighborhoodView::wall_spot(float nx, float ny, int level, float px, float py, BuyHeld& h) const
{
    // Where the mouse points: the wall it's on (stepped back a little toward
    // the camera), and the floor it reaches behind.
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    std::vector<std::array<float, 2>> points;
    const float hit = first_solid_hit(a, b);
    const float flat = std::hypot(b.x - a.x, b.y - a.y);
    if (hit <= 1 && flat > 1e-6f) {
        const float back = 0.15f / flat;
        points.push_back({a.x + (b.x - a.x) * (hit - back), a.y + (b.y - a.y) * (hit - back)});
    }
    points.push_back({px, py});
    // The camera's side: walls are hung on the side facing it.
    const float to_camera[2] = {a.x - b.x, a.y - b.y};
    static constexpr int dirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}; // the wall behind, by quarter turn
    float best = 1e9f;
    for (const auto& p : points) {
        const int tx0 = static_cast<int>(std::floor(p[0])), ty0 = static_cast<int>(std::floor(p[1]));
        for (int tx = tx0 - 1; tx <= tx0 + 1; ++tx) {
            for (int ty = ty0 - 1; ty <= ty0 + 1; ++ty) {
                if (tx < 0 || ty < 0 || tx >= m_buy_floor.width() || ty >= m_buy_floor.height()) continue;
                for (int q = 0; q < 4; ++q) {
                    const int dx = dirs[q][0], dy = dirs[q][1];
                    if (dx * to_camera[0] + dy * to_camera[1] > 0) continue; // its back to the camera
                    if (!m_buy_floor.wall_between(level, tx, ty, dx, dy)) continue;
                    // Nearest the point: the middle of that wall.
                    const float wx = tx + 0.5f + dx * 0.5f, wy = ty + 0.5f + dy * 0.5f;
                    const float d = std::hypot(wx - p[0], wy - p[1]);
                    if (d < best) {
                        best = d;
                        h.x = tx + 0.5f;
                        h.y = ty + 0.5f;
                        h.quarter = q;
                    }
                }
            }
        }
        if (best < 1e9f) return true; // the wall the mouse is on wins
    }
    return false;
}

bool NeighborhoodView::turned_in_slot(BuyHeld& h, int quarter)
{
    if (quarter == h.quarter) return false;
    h.quarter = quarter;
    if (h.holder) h.slot_place = placement(h.slot_place.m[12], h.slot_place.m[13], h.slot_place.m[14], quarter);
    return true;
}

void NeighborhoodView::snap_held(float x, float y)
{
    BuyHeld& h = *m_buy_held;
    const auto at = snap_to_tiles(h.outline, h.quarter, x, y);
    h.x = at[0];
    h.y = at[1];
}

void NeighborhoodView::update_purchase()
{
    if (!m_buy_held || m_selected < 0) return;
    BuyHeld& h = *m_buy_held;
    float mx = 0, my = 0;
    int ww = 0, wh = 0;
    SDL_Window* win = SDL_GetMouseFocus();
    if (!win) {
        h.on_lot = false;
        return;
    }
    SDL_GetWindowSize(win, &ww, &wh);
    SDL_GetMouseState(&mx, &my);
    if (ww <= 0 || wh <= 0) return;
    float px = 0, py = 0;
    const int level = cursor_floor(mx / ww, my / wh, m_view_level, px, py);
    // On a counter, a table, under a counter's top... (Not while it's being
    // turned: it stays in the slot it was over.)
    if (m_buy_rotating && h.holder && level >= 0) {
        const float dx = px - m_buy_anchor[0], dy = py - m_buy_anchor[1];
        if (dx * dx + dy * dy > 0.25f && turned_in_slot(h, quarter_of(std::atan2(-dx, dy)))) buy_sound("ui_object_rotate");
        return;
    }
    if (find_slot(mx / ww, my / wh, h)) {
        if (level >= 0 && !m_buy_rotating) m_buy_cursor = {px, py};
        h.on_lot = true;
        h.valid = placement_ok(h, h.why);
        h.tiles.clear();
        return;
    }
    if (level < 0) {
        h.on_lot = false;
        return;
    }
    // Dragging with the button held turns it to face the way the mouse
    // went from where the button went down, where it stays. (Measured from
    // the object's own middle instead, a click a little off it, or on the
    // far end of a bed, turned it round as it was put down.) What goes on a
    // wall faces out from it, so it isn't turned that way.
    if (!m_buy_rotating) m_buy_cursor = {px, py};
    if (m_buy_rotating && !h.on_wall) {
        const float dx = px - m_buy_anchor[0], dy = py - m_buy_anchor[1];
        if (dx * dx + dy * dy > 0.25f) {
            const int quarter = quarter_of(std::atan2(-dx, dy));
            if (quarter != h.quarter) buy_sound("ui_object_rotate");
            h.quarter = quarter;
        }
    } else if (h.on_wall) {
        // What hangs on a wall goes on the wall nearest the mouse, on the
        // camera's side of it, facing out.
        const auto at = snap_to_tiles(h.outline, h.quarter, px, py);
        h.x = at[0];
        h.y = at[1];
        wall_spot(mx / ww, my / wh, level, px, py, h);
    } else {
        // Snapped so its outline covers whole tiles.
        snap_held(px, py);
    }
    h.level = level;
    h.z = m_buy_floor.floor_height(level, h.x, h.y);
    h.on_lot = true;
    h.valid = placement_ok(h, h.why);
    // The tiles it covers, marked on the floor under it.
    LotWalkMap::Footprint f;
    f.min[0] = h.outline[0], f.min[1] = h.outline[1], f.max[0] = h.outline[2], f.max[1] = h.outline[3];
    const gfx::Mat4 at = placement(h.x, h.y, h.z, h.quarter);
    std::copy(at.m, at.m + 16, f.transform);
    h.tiles = LotWalkMap::covered_tiles(f);
    if (lower(h.resource).find("staircasestraight") != std::string::npos && held_stairs_short(h)) {
        h.tiles = {{static_cast<int>(std::floor(h.x)), static_cast<int>(std::floor(h.y))}};
    }
}

bool NeighborhoodView::placement_ok(const BuyHeld& h, std::string& why) const
{
    if (m_selected < 0 || m_buy_floor.levels() == 0) return false;
    if (h.holder) {
        if (!h.slot_free) why = "something is already there";
        return h.slot_free;
    }
    if (!(h.heights & 1) && !h.on_wall) {
        constexpr uint16_t kInCounters = 0x300; // a sink's place and the space under the top
        why = h.heights & ~kInCounters ? "it goes on a counter or a table" : "it goes in a counter";
        if (h.heights == 0x8) why = "it goes on a counter";
        return false;
    }
    const int32_t lot_id = m_lots[static_cast<size_t>(m_selected)].id;
    LotWalkMap::Footprint f;
    f.min[0] = h.outline[0], f.min[1] = h.outline[1], f.max[0] = h.outline[2], f.max[1] = h.outline[3];
    const gfx::Mat4 local = placement(h.x, h.y, h.z, h.quarter);
    std::copy(local.m, local.m + 16, f.transform);
    auto tiles = LotWalkMap::covered_tiles(f);
    // Short steps up to a foundation or deck take only their own tile.
    if (lower(h.resource).find("staircasestraight") != std::string::npos && held_stairs_short(h)) {
        tiles = {{static_cast<int>(std::floor(h.x)), static_cast<int>(std::floor(h.y))}};
    }
    std::set<std::pair<int, int>> mine;
    for (const auto& t : tiles) {
        if (t[0] < 0 || t[1] < 0 || t[0] >= m_buy_floor.width() || t[1] >= m_buy_floor.height()) {
            why = "off the lot";
            return false;
        }
        // Upstairs it needs a floor (the ground is everywhere).
        if (h.level != m_buy_floor.ground_level() && !m_buy_floor.walkable(h.level, t[0], t[1])) {
            why = "no floor there";
            return false;
        }
        mine.insert({t[0], t[1]});
    }
    if (h.on_wall && is_opening_name(h.resource)) return opening_ok(h, why);
    if (lower(h.resource).find("staircasestraight") != std::string::npos && !stairs_ok(h, why)) return false;
    if (is_pool_part(h.resource) && !pool_part_ok(h, why)) return false;
    if (h.on_wall) {
        // Hung on the wall behind it: half a tile back from its middle.
        const float yaw = static_cast<float>(h.quarter) * kPi / 2;
        const int bx = static_cast<int>(std::lround(std::sin(yaw))), by = static_cast<int>(std::lround(-std::cos(yaw)));
        const int tx = static_cast<int>(std::floor(h.x)), ty = static_cast<int>(std::floor(h.y));
        if (!m_buy_floor.wall_between(h.level, tx, ty, bx, by)) {
            why = "needs a wall behind it";
            return false;
        }
        return true;
    }
    if (!h.footprint) return true; // rugs and other flat things go anywhere
    // No wall through it.
    for (const auto& [x, y] : mine) {
        if (mine.contains({x + 1, y}) && m_buy_floor.wall_between(h.level, x, y, 1, 0)) {
            why = "a wall is in the way";
            return false;
        }
        if (mine.contains({x, y + 1}) && m_buy_floor.wall_between(h.level, x, y, 0, 1)) {
            why = "a wall is in the way";
            return false;
        }
    }
    // Not in a doorway, nor on stairs.
    if (auto inputs = m_lot_walk_inputs.find(lot_id); inputs != m_lot_walk_inputs.end()) {
        for (const auto& p : inputs->second.passages) {
            if (std::abs(p.z - h.z) > 1.0f) continue;
            if (mine.contains({p.x0, p.y0}) || mine.contains({p.x1, p.y1})) {
                why = "it would block a door";
                return false;
            }
        }
    }
    for (const auto& flight : m_buy_floor.flights()) {
        if ((flight.low_level == h.level && mine.contains({flight.low_x, flight.low_y})) ||
            (flight.high_level == h.level && mine.contains({flight.high_x, flight.high_y}))) {
            why = "it would block the stairs";
            return false;
        }
    }
    // Nor on another object's tiles.
    auto pickables = m_lot_pickables.find(lot_id);
    auto levels = m_lot_levels.find(lot_id);
    if (pickables != m_lot_pickables.end()) {
        for (size_t k = 0; k < pickables->second.size(); ++k) {
            if (h.from_lot && k == h.pickable) continue;
            const Pickable& p = pickables->second[k];
            if (levels != m_lot_levels.end() && p.offset < levels->second.content_level.size() &&
                levels->second.content_level[p.offset] == kSoldLevel) {
                continue;
            }
            if (std::abs(p.local.m[14] - h.z) > 1.0f) continue;
            auto fp = m_footprints.find(p.resource + "_cres");
            if (fp == m_footprints.end() || !fp->second) continue;
            LotWalkMap::Footprint g;
            g.min[0] = (*fp->second)[0], g.min[1] = (*fp->second)[1], g.max[0] = (*fp->second)[2], g.max[1] = (*fp->second)[3];
            std::copy(p.local.m, p.local.m + 16, g.transform);
            for (const auto& t : LotWalkMap::covered_tiles(g)) {
                if (mine.contains({t[0], t[1]})) {
                    why = "something is already there";
                    return false;
                }
            }
        }
    }
    // Nor on a Sim.
    for (const Walker& w : m_walkers) {
        if (w.level == h.level && mine.contains({static_cast<int>(std::floor(w.x)), static_cast<int>(std::floor(w.y))})) {
            why = "a Sim is standing there";
            return false;
        }
    }
    return true;
}

bool NeighborhoodView::place_purchase()
{
    if (!m_buy_held || m_selected < 0) return false;
    BuyHeld& h = *m_buy_held;
    if (!h.on_lot) return false;
    if (!h.valid) {
        log::info("Can't place {} here: {}", h.name, h.why);
        buy_sound("ui_error");
        return false;
    }
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto& contents = m_lot_contents[lot.id];
    auto& pickables = m_lot_pickables[lot.id];
    auto& levels = m_lot_levels[lot.id];
    auto& walk = m_lot_walk_inputs[lot.id];
    const gfx::Mat4 local = held_place(h);
    // Build mode's Undo takes it back (or back where it was).
    BuildStep step;
    step.kind = h.from_lot ? BuildStep::Moved : BuildStep::Bought;
    step.pickable = h.from_lot ? h.pickable : pickables.size();
    if (h.from_lot && h.pickable < pickables.size()) step.before = pickables[h.pickable].local;
    step.after = local;
    step.money = h.from_lot ? 0 : h.price;
    auto footprint_for = [&](const gfx::Mat4& at) {
        LotWalkMap::Footprint f;
        f.min[0] = (*h.footprint)[0], f.min[1] = (*h.footprint)[1], f.max[0] = (*h.footprint)[2], f.max[1] = (*h.footprint)[3];
        std::copy(at.m, at.m + 16, f.transform);
        f.walked_over = LotWalkMap::walked_over(h.resource);
        return f;
    };
    if (h.from_lot) {
        // Moved: the same object, somewhere else.
        // What stands on it comes along. In a slot nothing walks around it
        // (its holder is in the way already).
        const Pickable p = pickables[h.pickable];
        const auto id = static_cast<int16_t>(p.object_id);
        const auto o = m_vm_objects.find(id);
        const bool was_in_slot = o != m_vm_objects.end() && o->second.container != 0;
        if (h.footprint) {
            const auto same = [&](const LotWalkMap::Footprint& f) { return std::equal(f.transform, f.transform + 16, p.local.m); };
            const size_t had = std::erase_if(walk.objects, same);
            if (!h.holder && (had || was_in_slot)) walk.objects.push_back(footprint_for(local));
        }
        move_lot_object(h.pickable, local, h.level);
        for (const auto& [k, at] : h.carried) move_lot_object(k, local * at, h.level);
        put_in_slot(id, h.holder, h.slot);
        log::info("Moved {} to ({:.1f}, {:.1f}) on level {}", p.resource, h.x, h.y, h.level);
        buy_sound("ui_object_plop");
        m_buy_held.reset();
    } else {
        // Bought: a new object among the lot's contents, after the rest (and
        // before what follows them in the scene, such as the plumbob).
        if (m_lot_funds && *m_lot_funds < h.price) {
            log::info("Can't afford {} (§{})", h.name, h.price);
            return false;
        }
        const size_t offset = contents.size();
        const size_t at = m_lot_contents_start + offset;
        gfx::ModelInstance instance{h.model, m_lot_world * local};
        contents.push_back(instance);
        m_instances.insert(m_instances.begin() + static_cast<std::ptrdiff_t>(std::min(at, m_instances.size())), instance);
        if (m_plumbob_instance != SIZE_MAX && m_plumbob_instance >= at) ++m_plumbob_instance;
        if (levels.content_level.size() < contents.size()) levels.content_level.resize(contents.size(), -1);
        if (levels.content_spots.size() < contents.size()) levels.content_spots.resize(contents.size());
        levels.content_level[offset] = h.level;
        // Its own id for scripts, after every id on the lot.
        int16_t object_id = 1;
        for (const auto& [id, o] : m_vm_objects) {
            // (Not after those scripts make, numbered down from the top.)
            if (m_script_objects.contains(id) || m_virtual_parts.contains(id)) continue;
            object_id = std::max<int16_t>(object_id, static_cast<int16_t>(id + 1));
        }
        for (const auto& b : m_lot_bought[lot.id]) object_id = std::max<int16_t>(object_id, static_cast<int16_t>(b.object_id + 1));
        while (m_vm_objects.contains(object_id)) ++object_id;
        pickables.push_back({offset, h.resource, local, static_cast<uint16_t>(object_id)});
        // Stairs are walked over (sync_stairs), not around; doors and gates
        // through (sync_openings gives them their way across the wall), and
        // windows stand in a wall, as the lot's own do.
        if (!h.holder && h.footprint && lower(h.resource).find("staircase") == std::string::npos && !is_opening_name(h.resource)) {
            walk.objects.push_back(footprint_for(local));
        }
        m_lot_bought[lot.id].push_back({offset, h.guid, object_id});
        add_bought_vm_object(h.guid, object_id);
        if (h.holder) put_in_slot(object_id, h.holder, h.slot);
        if (m_lot_funds) *m_lot_funds -= h.price;
        want_bought(h.guid, h.price);
        buy_sound("ui_object_buy");
        m_buy_session.insert(pickables.size() - 1);
        log::info("Bought {} for §{} at ({:.1f}, {:.1f}) on level {}{}", h.name, h.price, h.x, h.y, h.level,
            m_lot_funds ? std::format("; §{} left", *m_lot_funds) : std::string());
        // With Shift held another is handed over, while it can be afforded.
        const bool another = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
        if (!another || (m_lot_funds && *m_lot_funds < h.price)) m_buy_held.reset();
    }
    rebuild_walk_map();
    show_lot_view();
    sync_openings();
    if (step.pickable < pickables.size()) note_build_step(step);
    return true;
}

void NeighborhoodView::add_bought_vm_object(uint32_t guid, int16_t object_id)
{
    const ObjectDefinition* def = m_definitions.find(guid);
    if (!def) return;
    remove_bought_vm_object(object_id);
    // Something of several tiles is there as its tiles, as on the lots the
    // game saves: its lead tile, the one with the model, by the id it was
    // bought with, the others made beside it (start_made). A hot tub's is at
    // the back, a bed's at its head; from the corner, Sims were sent to tiles
    // that weren't there. The whole isn't one of them:
    // scripts that go round the tiles looking for one (the foot of a bed's
    // side, a swing's seat) went round for ever from it.
    constexpr size_t kMasterId = objd_field::MasterId, kPart = objd_field::PartNumber;
    if (def->fields[kMasterId] != 0 && def->fields[kPart] == 0xFFFF) {
        const uint16_t set = def->fields[kMasterId];
        const ObjectDefinition* lead = nullptr; // marked so, or else the corner
        for (const uint32_t part : m_definitions.in_group(def->group)) {
            const ObjectDefinition* d = m_definitions.find(part);
            if (!d || d->fields[kMasterId] != set || d->fields[kPart] == 0xFFFF) continue;
            if (d->fields[objd_field::LeadTile] == 0 && (d->fields[kPart] != 0 || lead)) continue;
            lead = d;
            guid = part;
            if (d->fields[objd_field::LeadTile] != 0) break;
        }
        if (lead) def = lead;
    }
    m_vm_objects[object_id] = new_vm_object(*def, guid, object_id);
    if (def->fields[kMasterId] != 0 && def->fields[kPart] != 0xFFFF) {
        m_bought_tile = object_id;
    }
    m_vm.object_ids.insert(std::upper_bound(m_vm.object_ids.begin(), m_vm.object_ids.end(), object_id), object_id);
    face_as_drawn(object_id);
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    if (m_script_lot != lot) {
        forget_script_objects();
        m_script_lot = lot;
    }
    // Set up by its own scripts, as the game makes any object: without this
    // an alarm never watched for burglars, and nothing knew how good it was.
    m_vm.start_made(object_id, true);
    m_script_graphic.try_emplace(object_id, m_vm_objects[object_id].data[0]);
    m_bought_tile = 0;
    face_as_drawn(object_id);
}

void NeighborhoodView::remove_bought_vm_object(int16_t object_id)
{
    const auto o = m_vm_objects.find(object_id);
    if (o == m_vm_objects.end()) return;
    put_in_slot(object_id, 0, -1);
    // What its scripts made and hung on it (a phone's handset) goes with it.
    const std::vector<int16_t> held = o->second.slot_contents;
    for (const int16_t child : held) {
        if (child && m_script_objects.contains(child) && !m_adopted.contains(child)) m_vm.take_away(child);
    }
    m_vm.finish_removals();
    std::vector<int16_t> gone{object_id};
    for (const auto& [part, whole] : m_virtual_parts) {
        if (whole == object_id) gone.push_back(part);
    }
    for (const int16_t id : gone) {
        silence_object(id);
        // (A stereo sold while it plays takes its notes with it.)
        if (m_vm.effect) m_vm.effect(id, false, {}, {}, {});
        m_virtual_parts.erase(id);
        m_script_objects.erase(id);
        m_script_graphic.erase(id);
        m_vm.object_threads.erase(id);
        std::erase(m_vm.pending_mains, id);
        std::erase(m_vm.object_ids, id);
        m_vm_objects.erase(id);
    }
}

void NeighborhoodView::restore_buy_changes(const LotRecord& lot)
{
    // Scripts' state is read from the lot file each time it opens: objects
    // bought since come back in, objects sold go.
    if (auto bought = m_lot_bought.find(lot.id); bought != m_lot_bought.end()) {
        for (const auto& b : bought->second) add_bought_vm_object(b.guid, b.object_id);
    }
    if (auto sold = m_lot_sold.find(lot.id); sold != m_lot_sold.end()) {
        for (const uint16_t id : sold->second) {
            remove_bought_vm_object(static_cast<int16_t>(id));
        }
    }
}

void NeighborhoodView::rebuild_walk_map()
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    std::string error;
    auto arch = lot_architecture(lot, error);
    if (!arch) return;
    const auto& inputs = m_lot_walk_inputs[lot.id];
    m_walk_map = LotWalkMap(*arch, inputs.objects, inputs.passages, inputs.stairs);
}

std::optional<size_t> NeighborhoodView::movable_object_at(float nx, float ny) const
{
    if (m_selected < 0) return std::nullopt;
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    const int k = pick_object(a, b);
    if (k < 0) return std::nullopt;
    const auto& pickables = m_lot_pickables.at(m_lots[static_cast<size_t>(m_selected)].id);
    // Build mode's things (stairs, the mailbox's post) aren't Buy mode's to move.
    const std::string name = lower(pickables[static_cast<size_t>(k)].resource);
    // Build mode's hand moves straight staircases, doors and windows.
    if (name.find("staircase") != std::string::npos || name.find("stair") == 0) {
        if (!build_mode() || name.find("staircasestraight") == std::string::npos) return std::nullopt;
        return static_cast<size_t>(k);
    }
    if (build_mode() && !is_opening_name(name)) return std::nullopt;
    return static_cast<size_t>(k);
}

void NeighborhoodView::set_buy_hover(int pickable)
{
    if (pickable == m_buy_hover) return;
    auto set = [&](int k, float value) {
        if (k < 0 || m_selected < 0) return;
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        if (static_cast<size_t>(k) >= pickables.size()) return;
        const size_t instance = m_lot_contents_start + pickables[static_cast<size_t>(k)].offset;
        if (instance < m_instances.size()) m_instances[instance].highlight = value;
    };
    set(m_buy_hover, 0);
    m_buy_hover = pickable;
    set(m_buy_hover, 0.6f);
}

int NeighborhoodView::object_value(size_t pickable) const
{
    if (m_selected < 0) return 0;
    const int32_t lot_id = m_lots[static_cast<size_t>(m_selected)].id;
    const auto& pickables = m_lot_pickables.at(lot_id);
    if (pickable >= pickables.size()) return 0;
    auto o = m_vm_objects.find(static_cast<int16_t>(pickables[pickable].object_id));
    if (o == m_vm_objects.end()) return 0;
    const auto& d = o->second.definition;
    // (Of several tiles: the whole's price, not the tile's.)
    const uint32_t whole = d[objd_field::MasterId] ? master_guid(o->second.private_group, d[objd_field::MasterId]) : 0;
    const ObjectDefinition* def = m_definitions.find(whole ? whole : o->second.guid);
    const int price = def ? def->fields[objd_field::Price] : d[objd_field::Price];
    // Bought since Buy mode opened: all of it back, as in the game.
    if (m_buy_session.contains(pickable)) return price;
    return buy_sale_value(price, def ? def->fields[objd_field::InitialDepreciation] : d[objd_field::InitialDepreciation],
        def ? def->fields[objd_field::DepreciationLimit] : d[objd_field::DepreciationLimit]);
}

bool NeighborhoodView::sell_object(size_t pickable, bool with_sound)
{
    if (m_selected < 0) return false;
    const int32_t lot_id = m_lots[static_cast<size_t>(m_selected)].id;
    auto& pickables = m_lot_pickables[lot_id];
    if (pickable >= pickables.size()) return false;
    if (object_in_use(pickable)) {
        log::info("{} is in use and can't be sold", pickables[pickable].resource);
        return false;
    }
    // What stands on it is sold too (food and the like is thrown out).
    const std::vector<size_t> on_it = things_on(pickable);
    for (const size_t k : on_it) {
        if (!object_in_use(k)) continue;
        log::info("{} on {} is in use, so it can't be sold", pickables[k].resource, pickables[pickable].resource);
        return false;
    }
    for (const size_t k : on_it) {
        const auto id = static_cast<int16_t>(pickables[k].object_id);
        if (id && (!m_script_objects.contains(id) || m_adopted.contains(id))) sell_object(k, false);
    }
    Pickable& p = pickables[pickable];
    const int value = object_value(pickable);
    // Out of what Sims walk around, off the floor and out of scripts' reach.
    auto& walk = m_lot_walk_inputs[lot_id];
    std::erase_if(walk.objects, [&](const LotWalkMap::Footprint& f) { return std::equal(f.transform, f.transform + 16, p.local.m); });
    show_lot_object(pickable, false);
    m_lot_sold[lot_id].insert(p.object_id);
    remove_bought_vm_object(static_cast<int16_t>(p.object_id));
    if (m_lot_funds) *m_lot_funds += value;
    note_build_step({BuildStep::Sold, pickable, {}, {}, value});
    if (m_buy_hover == static_cast<int>(pickable)) set_buy_hover(-1);
    m_buy_session.erase(pickable);
    log::info("Sold {} for §{}{}", p.resource, value, m_lot_funds ? std::format("; §{} to spend", *m_lot_funds) : std::string());
    rebuild_walk_map();
    sync_openings();
    if (with_sound) buy_sound("ui_object_sell");
    return true;
}

bool NeighborhoodView::buy_event(const SDL_Event& ev)
{
    // In Build mode: what's held, or the hand on doors and windows.
    if (!buy_mode() && (!build_mode() || (!m_buy_held && holding_build_tool()))) return false;
    // The doors and windows as they stand, before anything is changed.
    if (m_selected >= 0 && !m_opening_spots.contains(m_lots[static_cast<size_t>(m_selected)].id)) {
        m_opening_spots[m_lots[static_cast<size_t>(m_selected)].id] = opening_spots();
    }
    auto window_pos = [](SDL_WindowID id, float x, float y, float& nx, float& ny) {
        SDL_Window* win = SDL_GetWindowFromID(id);
        int ww = 0, wh = 0;
        if (win) SDL_GetWindowSize(win, &ww, &wh);
        if (ww <= 0 || wh <= 0) return false;
        nx = x / ww;
        ny = y / wh;
        return true;
    };
    switch (ev.type) {
    case SDL_EVENT_KEY_DOWN:
        if (m_buy_held) {
            // , and . turn what's held (the camera's quarter turns otherwise).
            if (ev.key.key == SDLK_COMMA) {
                turned_in_slot(*m_buy_held, (m_buy_held->quarter + 1) & 3);
                buy_sound("ui_object_rotate");
                update_purchase();
                return true;
            }
            if (ev.key.key == SDLK_PERIOD) {
                turned_in_slot(*m_buy_held, (m_buy_held->quarter + 3) & 3);
                buy_sound("ui_object_rotate");
                update_purchase();
                return true;
            }
            // Delete sells what's held (or puts a new one back on the shelf).
            if (ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) {
                if (m_buy_held->from_lot) {
                    const size_t k = m_buy_held->pickable;
                    for (const auto& [on_it, at] : m_buy_held->carried) show_lot_object(on_it, true);
                    m_buy_held.reset();
                    show_lot_object(k, true);
                    sell_object(k);
                } else {
                    m_buy_held.reset();
                }
                return true;
            }
        } else if ((ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) && m_buy_hover >= 0) {
            sell_object(static_cast<size_t>(m_buy_hover));
            return true;
        }
        return false;
    case SDL_EVENT_MOUSE_MOTION: {
        float nx = 0, ny = 0;
        if (!window_pos(ev.motion.windowID, ev.motion.x, ev.motion.y, nx, ny)) return false;
        if (m_buy_held) {
            set_buy_hover(-1);
            update_purchase();
        } else if (!m_panning && !m_orbiting) {
            const auto k = movable_object_at(nx, ny);
            set_buy_hover(k ? static_cast<int>(*k) : -1);
        }
        return false; // the camera still pans and turns
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (ev.button.button == SDL_BUTTON_RIGHT && m_buy_held && !(SDL_GetModState() & SDL_KMOD_CTRL)) {
            // A right click puts back what's held, as Esc does.
            cancel_purchase();
            return true;
        }
        if (ev.button.button != SDL_BUTTON_LEFT) return false;
        if (m_buy_held && m_buy_held->on_lot) {
            // Holding the button down and dragging turns it before it's put down.
            m_buy_rotating = true;
            m_buy_anchor = m_buy_cursor;
        }
        m_drag = 0;
        m_rotating = true;
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (ev.button.button != SDL_BUTTON_LEFT) return false;
        m_rotating = false;
        float nx = 0, ny = 0;
        if (!window_pos(ev.button.windowID, ev.button.x, ev.button.y, nx, ny)) return true;
        if (m_buy_held) {
            if (m_buy_rotating) update_purchase();
            m_buy_rotating = false;
            place_purchase();
            update_purchase();
            return true;
        }
        // The hand: picks up what's under it, to move it.
        if (const auto k = movable_object_at(nx, ny)) {
            if (object_in_use(*k)) {
                log::info("{} is in use and can't be moved", m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id][*k].resource);
                return true;
            }
            const auto& p = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id][*k];
            const size_t instance = m_lot_contents_start + p.offset;
            BuyHeld h;
            h.from_lot = true;
            h.pickable = *k;
            h.resource = p.resource;
            h.name = p.resource;
            // Stairs are picked up whole, whatever length they were.
            const bool stairs = lower(p.resource).find("staircasestraight") != std::string::npos;
            h.model = instance < m_instances.size() && !stairs ? m_instances[instance].model : model_id(p.resource + "_cres");
            h.quarter = quarter_of(std::atan2(p.local.m[1], p.local.m[0]));
            h.x = p.local.m[12];
            h.y = p.local.m[13];
            h.z = p.local.m[14];
            set_up_held(h);
            const auto o = m_vm_objects.find(static_cast<int16_t>(p.object_id));
            if (o != m_vm_objects.end()) h.heights = object_heights(o->second.guid);
            for (const size_t on_it : things_on(*k)) {
                h.carried.emplace_back(on_it, p.local.inverse() * m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id][on_it].local);
            }
            if (std::any_of(h.carried.begin(), h.carried.end(), [&](const auto& c) { return object_in_use(c.first); })) {
                log::info("Something on {} is in use, so it can't be moved", p.resource);
                return true;
            }
            set_buy_hover(-1);
            show_lot_object(*k, false);
            for (const auto& [on_it, at] : h.carried) show_lot_object(on_it, false);
            sync_openings();
            buy_sound("ui_object_pickup");
            m_buy_held = std::move(h);
            update_purchase();
        }
        return true;
    }
    default:
        return false;
    }
}

void NeighborhoodView::draw_purchase(const gfx::Mat4& vp, const gfx::Lighting& light, const gfx::LampGrid* lamps)
{
    if (!m_buy_held || !m_buy_held->on_lot || m_buy_held->model < 0) return;
    const BuyHeld& h = *m_buy_held;
    std::vector<gfx::ModelInstance> draw;
    // The tiles it would take, marked on the floor (over sloping ground, at
    // the tile's highest corner).
    const int grid = buy_grid_model(h.valid);
    if (grid >= 0) {
        for (const auto& t : h.tiles) {
            const float x = static_cast<float>(t[0]), y = static_cast<float>(t[1]);
            float z = -1e9f;
            for (float cx : {x + 0.01f, x + 0.99f}) {
                for (float cy : {y + 0.01f, y + 0.99f}) z = std::max(z, m_buy_floor.floor_height(h.level, cx, cy));
            }
            draw.push_back({grid, m_lot_world * gfx::Mat4::translation(x, y, z + 0.02f)});
        }
    }
    // The object itself: lit where it can go, red where it can't.
    // Stairs held against a foundation or deck show as the short steps they'd be.
    int model = h.model;
    if (lower(h.resource).find("staircasestraight") != std::string::npos && held_stairs_short(h)) {
        model = short_stairs_model(h.resource);
    }
    gfx::ModelInstance ghost{model, m_lot_world * held_place(h)};
    ghost.highlight = h.valid ? 0.35f : -0.8f;
    draw.push_back(ghost);
    for (const auto& [k, at] : h.carried) {
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        const size_t instance = k < pickables.size() ? m_lot_contents_start + pickables[k].offset : m_instances.size();
        if (instance >= m_instances.size()) continue;
        gfx::ModelInstance on_it{m_instances[instance].model, m_lot_world * held_place(h) * at};
        on_it.highlight = ghost.highlight;
        draw.push_back(on_it);
    }
    m_model_renderer.draw(vp, draw, light, lamps);
}

std::string NeighborhoodView::buy_status() const
{
    if (!buy_mode() && !build_mode()) return {};
    if (m_buy_held) {
        const BuyHeld& h = *m_buy_held;
        std::string s = h.from_lot ? std::format("Moving {}", h.name) : std::format("Placing {} (§{})", h.name, h.price);
        if (h.on_lot && !h.valid && !h.why.empty()) s += ": " + h.why;
        return s + (h.from_lot ? "   , . turn   Delete sells   Esc puts back" : "   , . turn   Shift: buy another   Esc puts back");
    }
    if (m_buy_hover >= 0) {
        const auto& p = m_lot_pickables.at(m_lots[static_cast<size_t>(m_selected)].id)[static_cast<size_t>(m_buy_hover)];
        return std::format("{}: click to move, Delete sells for §{}", p.resource, object_value(static_cast<size_t>(m_buy_hover)));
    }
    return {};
}

} // namespace genie
