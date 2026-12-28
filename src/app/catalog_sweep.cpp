// The interaction sweep over the whole catalog (--sweep-catalog), and what
// both sweeps look out for.
//
// A lot has only so many kinds of object. Over the catalog, each thing the
// game sells is bought, stood where it can go with room around it, used in
// every way its pie menu offers, and sold again, so scripts nobody has tried
// are tried too.
//
// A script that ends isn't one that looked right. Each kind of mistake found
// by playing so far has a check here, made as every interaction runs and
// once it's over (docs/script-lessons.md says what each came from).

#include "app/neighborhood_view.h"

#include "content/buy_catalog.h"
#include "core/log.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <string_view>
#include <utility>

namespace genie {

namespace {

constexpr float kPi = 3.14159265f;

// What genie says as it goes when something a script asked for isn't there.
constexpr std::array<std::pair<std::string_view, std::string_view>, 11> kSaid{{
    {"Animation ", "animation not found"},
    {"Model unavailable", "model not found"},
    {"Effect ", "effect not found"},
    {"Effect texture ", "effect texture not found"},
    {"Notification token not filled in", "text not filled in"},
    {"Texture ", "texture not found"},
    {": no such material", "material not found"},
    {"has no moving parts for", "object animation moves nothing"},
    {", which can't be moved", "object can't be moved"},
    {": 0 clip(s)", "sound without clips"},
    {"couldn't get there", "no way there"},
}};

bool says_missing(std::string_view m)
{
    for (const std::string_view w : {"not found", "unavailable", "unknown", "not filled in", "no such material", "no moving parts", "can't be moved", ": 0 clip(s)", "couldn't get"}) {
        if (m.find(w) != std::string_view::npos) return true;
    }
    return false;
}

} // namespace

void NeighborhoodView::sweep_note(const std::string& kind, const std::string& detail)
{
    if (!m_sweep || m_sweep->phase != Sweep::Phase::Running) return;
    auto& all = m_sweep->findings[kind];
    if (all.size() < 8) all.insert(detail);
}

void NeighborhoodView::sweep_check_laid_over(const SimSkeleton& skeleton, const Animation& base, bool mirrored,
    const std::vector<SimTransform>& pose, const std::string& name)
{
    const int left = skeleton.find("l_thigh"), right = skeleton.find("r_thigh");
    if (left < 0 || right < 0 || pose.size() < skeleton.bones.size()) return;
    std::vector<SimTransform> under = pose_skeleton(skeleton, base, static_cast<float>(base.duration_ticks), Animation::Skeletons::Sim);
    if (mirrored) mirror_pose(skeleton, under);
    // Where the hips are, and which way they face.
    const auto hips = [&](const std::vector<SimTransform>& p) {
        const auto &l = p[static_cast<size_t>(left)], &r = p[static_cast<size_t>(right)];
        return std::array<float, 4>{(l.m[0][3] + r.m[0][3]) / 2, (l.m[1][3] + r.m[1][3]) / 2, (l.m[2][3] + r.m[2][3]) / 2,
            std::atan2(l.m[1][3] - r.m[1][3], l.m[0][3] - r.m[0][3])};
    };
    const auto was = hips(under), is = hips(pose);
    const float turned = std::fabs(std::remainder(is[3] - was[3], 2 * kPi)) * 180 / kPi;
    const float moved = std::hypot(is[0] - was[0], is[1] - was[1], is[2] - was[2]);
    if (turned > 50 || moved > 0.3f) sweep_note("laid over the pose somewhere else", std::format("{}: turned {:.0f}, moved {:.2f}", name, turned, moved));
}

void NeighborhoodView::sweep_heard(std::string_view message)
{
    if (!m_sweep || m_sweep->phase != Sweep::Phase::Running || !says_missing(message)) return;
    for (const auto& [text, kind] : kSaid) {
        if (message.find(text) == std::string_view::npos) continue;
        sweep_note(std::string(kind), std::string(message.substr(0, 160)));
        return;
    }
}

void NeighborhoodView::sweep_begin_checks()
{
    m_sweep->findings.clear();
    m_sweep->made_before.clear();
    m_sweep->made_before.insert(m_script_objects.begin(), m_script_objects.end());
}

void NeighborhoodView::sweep_end_checks()
{
    Sweep& s = *m_sweep;
    const Walker& w = m_walkers[static_cast<size_t>(s.sim)];

    // What its scripts made and left: standing on something, in something,
    // or in the air?
    for (const int16_t id : m_script_objects) {
        if (s.made_before.contains(id) || m_script_held.contains(id)) continue;
        const auto o = m_vm_objects.find(id);
        const Pickable* p = pickable_of(id);
        if (!p || o == m_vm_objects.end() || o->second.container) continue;
        const size_t instance = m_lot_contents_start + p->offset;
        if (instance >= m_instances.size() || !m_instances[instance].visible) continue;
        const float x = p->local.m[12], y = p->local.m[13], z = p->local.m[14];
        const float floor = m_walk_map.floor_height(m_walk_map.level_at(x, y, z), x, y);
        if (z - floor > 0.15f) sweep_note("left in the air", std::format("{} {:.2f} above the floor", p->resource, z - floor));
    }
    for (const std::string& e : effects_on_nothing()) sweep_note("effect left behind", e);

    if (w.away) sweep_note("the Sim is gone", "out of the world");
    if (!w.seated_in && !w.away) {
        const int tx = static_cast<int>(std::floor(w.x)), ty = static_cast<int>(std::floor(w.y));
        // (By a wall or in a counter's corner a step away from free floor is fine.)
        bool free = false;
        for (const auto& [dx, dy] : {std::pair{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}}) free = free || m_walk_map.walkable(w.level, tx + dx, ty + dy);
        if (!free) sweep_note("the Sim ends inside something", std::format("({:.1f}, {:.1f})", w.x, w.y));
    }
    const bool holds = std::any_of(m_script_held.begin(), m_script_held.end(),
        [&](const auto& held) { return held.second == static_cast<int16_t>(w.object_id); });
    for (const Walker::Overlay& o : w.overlays) {
        if (o.carry && !holds) sweep_note("still carrying nothing", o.name);
    }
}

bool NeighborhoodView::sweep_place(std::string& why)
{
    BuyHeld& h = *m_buy_held;
    const Sweep& s = *m_sweep;
    why = "nowhere it can go";
    const auto put = [&] {
        h.on_lot = true;
        h.valid = placement_ok(h, h.why);
        if (!h.valid) {
            why = h.why;
            return false;
        }
        return place_purchase();
    };
    const auto reached = [&](int level, int x, int y) {
        if (!m_walk_map.walkable(level, x, y)) return false;
        const auto way = m_walk_map.find_path(s.home_level, {s.home_x, s.home_y}, level, {static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
        return !way.empty() && way.back().level == level && std::hypot(way.back().x - x - 0.5f, way.back().y - y - 0.5f) < 0.5f;
    };

    if (!(h.heights & 1) && !h.on_wall) {
        // On or in another object: the first free slot that takes it and
        // that the Sim can get to.
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        for (const Pickable& p : pickables) {
            const auto o = m_vm_objects.find(static_cast<int16_t>(p.object_id));
            if (!p.object_id || o == m_vm_objects.end() || o->second.person || o->second.container) continue;
            const ObjectDefinition* def = m_definitions.find(o->second.guid);
            if (!def) continue;
            const std::vector<int> kinds = container_slot_kinds(m_resources, *def);
            for (size_t k = 0; k < kinds.size(); ++k) {
                if (kinds[k] < 2 || kinds[k] > 16 || !(h.heights >> (kinds[k] - 1) & 1) || !slot_is_free(o->second, kinds, k, 0)) continue;
                const auto on = container_slot(o->second, p.resource, k);
                if (!on) continue;
                h.slot_place = p.local * *on;
                h.x = h.slot_place.m[12], h.y = h.slot_place.m[13], h.z = h.slot_place.m[14];
                h.level = m_buy_floor.level_at(p.local.m[12], p.local.m[13], p.local.m[14]);
                const int tx = static_cast<int>(std::floor(h.x)), ty = static_cast<int>(std::floor(h.y));
                if (!reached(h.level, tx + 1, ty) && !reached(h.level, tx - 1, ty) && !reached(h.level, tx, ty + 1) && !reached(h.level, tx, ty - 1)) continue;
                h.holder = static_cast<int16_t>(p.object_id);
                h.slot = static_cast<int>(k);
                h.slot_free = true;
                h.quarter = static_cast<int>(std::lround(std::atan2(h.slot_place.m[1], h.slot_place.m[0]) / (kPi / 2))) & 3;
                if (put()) return true;
            }
        }
        h.holder = 0;
        return false;
    }

    // On the floor or a wall: the nearest place to the Sim, with a tile free
    // all around if there is one (on a wall, in front of it).
    std::vector<std::array<int, 3>> tiles;
    for (int level = 0; level < m_buy_floor.levels(); ++level) {
        for (int x = 0; x < m_buy_floor.width(); ++x) {
            for (int y = 0; y < m_buy_floor.height(); ++y) {
                if (m_walk_map.walkable(level, x, y)) tiles.push_back({level, x, y});
            }
        }
    }
    const auto far = [&](const std::array<int, 3>& t) {
        return std::hypot(static_cast<float>(t[1]) + 0.5f - s.home_x, static_cast<float>(t[2]) + 0.5f - s.home_y) + 20.0f * static_cast<float>(std::abs(t[0] - s.home_level));
    };
    std::sort(tiles.begin(), tiles.end(), [&](const auto& a, const auto& b) { return far(a) < far(b); });
    for (const int room : {1, 0}) {
        for (const auto& [level, x, y] : tiles) {
            for (int quarter = 0; quarter < 4; ++quarter) {
                h.quarter = quarter;
                h.level = level;
                if (h.on_wall) {
                    h.x = static_cast<float>(x) + 0.5f, h.y = static_cast<float>(y) + 0.5f;
                } else {
                    snap_held(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                }
                h.z = m_buy_floor.floor_height(level, h.x, h.y);
                if (!placement_ok(h, h.why)) {
                    why = h.why;
                    continue;
                }
                const bool side = quarter & 1;
                const float rx = std::max(std::abs(side ? h.outline[3] : h.outline[2]), std::abs(side ? h.outline[1] : h.outline[0]));
                const float ry = std::max(std::abs(side ? h.outline[2] : h.outline[3]), std::abs(side ? h.outline[0] : h.outline[1]));
                // (Not on top of the Sim's own spot: it couldn't get out.)
                if (!h.on_wall && level == s.home_level && std::abs(h.x - s.home_x) < rx + 0.5f && std::abs(h.y - s.home_y) < ry + 0.5f) continue;
                if (!h.on_wall && room) {
                    bool clear = true;
                    for (int tx = static_cast<int>(std::floor(h.x - rx - 0.9f)); clear && tx <= static_cast<int>(std::floor(h.x + rx + 0.9f)); ++tx) {
                        for (int ty = static_cast<int>(std::floor(h.y - ry - 0.9f)); clear && ty <= static_cast<int>(std::floor(h.y + ry + 0.9f)); ++ty) {
                            clear = m_walk_map.walkable(level, tx, ty);
                        }
                    }
                    if (!clear) continue;
                }
                if (!reached(level, x, y)) break; // no turn of it helps
                if (put()) return true;
            }
        }
    }
    return false;
}

void NeighborhoodView::sweep_buy_next()
{
    Sweep& s = *m_sweep;
    const size_t n = s.catalog_next++;
    const BuyItem& item = s.catalog[n];
    s.bought.reset();
    std::string why;
    // (Money is no object here.)
    if (m_lot_funds) m_lot_funds = std::max<int64_t>(*m_lot_funds, 900000);
    set_buy_mode(true);
    const size_t before = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id].size();
    if (!hold_purchase(item)) {
        why = "it can't be held";
    } else if (sweep_place(why)) {
        s.bought = before;
    }
    cancel_purchase();
    set_buy_mode(false);
    log::info("Catalog {}/{}: {} ({}): {}", n + 1, s.catalog.size(), item.name, item.model, s.bought ? "bought" : why);
    if (!s.bought) s.not_placed.emplace_back(item.model, why);
}

void NeighborhoodView::sweep_sell()
{
    Sweep& s = *m_sweep;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    Walker& w = m_walkers[static_cast<size_t>(s.sim)];
    if (w.seated_in) leave_seat(w);
    // What its scripts made goes first, so the lot is as it was.
    std::vector<int16_t> made;
    for (const int16_t id : m_script_objects) {
        if (!s.lot_made.contains(id) && !m_adopted.contains(id) && !m_virtual_parts.contains(id)) made.push_back(id);
    }
    for (const int16_t id : made) {
        const auto o = m_vm_objects.find(id);
        if (o != m_vm_objects.end() && !o->second.person) m_vm.take_away(id);
    }
    m_vm.finish_removals();
    if (s.bought && *s.bought < pickables.size()) {
        set_buy_mode(true);
        if (!sell_object(*s.bought, false)) log::info("Catalog: {} couldn't be sold", pickables[*s.bought].resource);
        set_buy_mode(false);
    }
    s.bought.reset();
}

} // namespace genie
