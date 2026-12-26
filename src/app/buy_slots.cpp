// Buy mode's objects in other objects' slots.
//
// Much of what the game sells doesn't stand on the floor: a microwave goes on
// a counter, a lamp on an end table, a sink or a dishwasher into a counter's
// cabinet. A container's SLOT lists the places it has and what kind each is,
// and an object's Init script sets the kinds of place it can go (object data
// 4). Which look a counter takes for what's in it is up to its own scripts,
// which the object put there asks to look again.

#include "app/neighborhood_view.h"

#include "content/object_state.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace genie {

namespace {

constexpr float kPi = 3.14159265f;
// Kinds of slot (container_slot_kinds).
constexpr int kCounterTop = 4, kInCounter = 9, kUnderCounter = 10;

gfx::Mat4 standing_at(float x, float y, float z, int quarter)
{
    return gfx::Mat4::translation(x, y, z) * gfx::Mat4::rotation_z(static_cast<float>(quarter) * kPi / 2);
}

// How far the ray from `a` to `b` passes from `p`.
float ray_distance(const gfx::Vec3& a, const gfx::Vec3& b, const gfx::Vec3& p)
{
    const gfx::Vec3 d = b - a;
    const float t = std::clamp(gfx::dot(p - a, d) / std::max(gfx::dot(d, d), 1e-9f), 0.0f, 1.0f);
    const gfx::Vec3 off = p - (a + d * t);
    return std::sqrt(gfx::dot(off, off));
}

constexpr int kSoldLevel = 1 << 20; // a content level no floor reaches (buy_mode.cpp)

} // namespace

gfx::Mat4 NeighborhoodView::held_place(const BuyHeld& h)
{
    return h.holder ? h.slot_place : standing_at(h.x, h.y, h.z, h.quarter);
}

bool NeighborhoodView::is_bought(int16_t object_id, int32_t lot) const
{
    const auto bought = m_lot_bought.find(lot);
    return bought != m_lot_bought.end() &&
           std::any_of(bought->second.begin(), bought->second.end(), [&](const Bought& b) { return b.object_id == object_id; });
}

uint16_t NeighborhoodView::object_heights(uint32_t guid)
{
    if (const auto it = m_object_heights.find(guid); it != m_object_heights.end()) return it->second;
    constexpr size_t kMultiTile = 10, kHeights = 4;
    uint16_t heights = 1;
    const ObjectDefinition* def = m_definitions.find(guid);
    // (Only things of one tile fit in a slot.)
    if (def && def->group && def->fields[kMultiTile] == 0) {
        // One is set up for a moment, out of sight and making nothing.
        int16_t id = 32000;
        while (m_vm_objects.contains(id)) ++id;
        m_vm_objects.emplace(id, new_vm_object(*def, guid, id));
        auto create = std::exchange(m_vm.create_object, nullptr);
        auto effect = std::exchange(m_vm.effect, nullptr);
        auto sound = std::exchange(m_vm.sound, nullptr);
        auto overlay = std::exchange(m_vm.object_overlay, nullptr);
        m_vm.run_init(id);
        m_vm.create_object = std::move(create);
        m_vm.effect = std::move(effect);
        m_vm.sound = std::move(sound);
        m_vm.object_overlay = std::move(overlay);
        if (const auto o = m_vm_objects.find(id); o != m_vm_objects.end()) {
            if (o->second.data[kHeights]) heights = static_cast<uint16_t>(o->second.data[kHeights]);
            m_vm_objects.erase(o);
        }
        log::debug("{} can go at heights {:X}", def->name, heights);
    }
    return m_object_heights[guid] = heights;
}

bool NeighborhoodView::slot_is_free(const VmObject& holder, const std::vector<int>& kinds, size_t slot, int16_t held) const
{
    const auto taken = [&](size_t k) {
        return k < holder.slot_contents.size() && holder.slot_contents[k] && holder.slot_contents[k] != held;
    };
    if (taken(slot)) return false;
    // A sink takes the whole of its counter: nothing goes on or under it.
    for (size_t k = 0; k < kinds.size(); ++k) {
        if (!taken(k)) continue;
        if (kinds[k] == kInCounter && (kinds[slot] == kCounterTop || kinds[slot] == kUnderCounter)) return false;
        if (kinds[slot] == kInCounter && (kinds[k] == kCounterTop || kinds[k] == kUnderCounter)) return false;
    }
    return true;
}

bool NeighborhoodView::find_slot(float nx, float ny, BuyHeld& h)
{
    h.holder = 0;
    h.slot = -1;
    if (m_selected < 0 || h.on_wall || (h.heights & ~1u) == 0) return false;
    const auto list = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (list == m_lot_pickables.end()) return false;
    const std::vector<Pickable>& pickables = list->second;
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    const int16_t held = h.from_lot && h.pickable < pickables.size() ? static_cast<int16_t>(pickables[h.pickable].object_id) : int16_t{0};

    struct Spot {
        const Pickable* holder = nullptr;
        size_t slot = 0;
        gfx::Mat4 place;
        float distance = 1e9f;
        bool free = false;
        int kind = 0;
    } best;
    const auto look_at = [&](const Pickable& p, float reach) {
        const auto o = m_vm_objects.find(static_cast<int16_t>(p.object_id));
        if (!p.object_id || static_cast<int16_t>(p.object_id) == held || o == m_vm_objects.end() || o->second.person) return;
        const ObjectDefinition* def = m_definitions.find(o->second.guid);
        if (!def) return;
        auto kinds = m_slot_kinds.find(o->second.guid);
        if (kinds == m_slot_kinds.end()) kinds = m_slot_kinds.emplace(o->second.guid, container_slot_kinds(m_resources, *def)).first;
        for (size_t k = 0; k < kinds->second.size(); ++k) {
            const int kind = kinds->second[k];
            if (kind < 2 || kind > 16 || !(h.heights >> (kind - 1) & 1)) continue;
            const auto on = container_slot(o->second, p.resource, k);
            if (!on) continue;
            Spot s{&p, k, p.local * *on, 0, slot_is_free(o->second, kinds->second, k, held), kind};
            // (What goes under a counter's top is pointed at by its middle.)
            const float up = kind == kUnderCounter || kind == kInCounter ? 0.5f : 0.1f;
            s.distance = ray_distance(a, b, {s.place.m[12], s.place.m[13], s.place.m[14] + up});
            if (s.distance > reach) continue;
            if (s.free != best.free ? s.free : s.distance < best.distance) best = s;
        }
    };
    // What the mouse is on, or what that stands on.
    if (const int k = pick_object(a, b); k >= 0) {
        const Pickable* p = &pickables[static_cast<size_t>(k)];
        for (int up = 0; p && up < 4 && !best.holder; ++up) {
            look_at(*p, 1e8f);
            const auto o = m_vm_objects.find(static_cast<int16_t>(p->object_id));
            p = o != m_vm_objects.end() && o->second.container ? pickable_of(o->second.container) : nullptr;
        }
    }
    // What can't stand on the floor goes to the nearest place it can.
    if (!best.holder && !(h.heights & 1)) {
        const auto levels = m_lot_levels.find(list->first);
        for (const Pickable& p : pickables) {
            const size_t instance = m_lot_contents_start + p.offset;
            if (instance >= m_instances.size() || !m_instances[instance].visible) continue;
            if (levels != m_lot_levels.end() && p.offset < levels->second.content_level.size() && levels->second.content_level[p.offset] == kSoldLevel) continue;
            look_at(p, 0.7f);
        }
    }
    if (!best.holder) {
        h.last_holder = 0;
        return false;
    }
    h.holder = static_cast<int16_t>(best.holder->object_id);
    h.slot = static_cast<int>(best.slot);
    h.slot_free = best.free;
    // In a counter it faces as the counter does; on one it starts out so, and
    // can be turned.
    const auto quarter = [](const gfx::Mat4& m) { return static_cast<int>(std::lround(std::atan2(m.m[1], m.m[0]) / (kPi / 2))) & 3; };
    if (h.last_holder != h.holder || best.kind == kInCounter || best.kind == kUnderCounter) h.quarter = quarter(best.place);
    h.last_holder = h.holder;
    h.slot_place = quarter(best.place) == h.quarter ? best.place : standing_at(best.place.m[12], best.place.m[13], best.place.m[14], h.quarter);
    h.x = best.place.m[12];
    h.y = best.place.m[13];
    h.z = best.place.m[14];
    h.level = m_buy_floor.level_at(best.holder->local.m[12], best.holder->local.m[13], best.holder->local.m[14]);
    return true;
}

std::vector<size_t> NeighborhoodView::things_on(size_t pickable) const
{
    std::vector<size_t> out;
    if (m_selected < 0) return out;
    const auto list = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (list == m_lot_pickables.end() || pickable >= list->second.size()) return out;
    const auto& pickables = list->second;
    const std::function<void(int16_t, int)> look = [&](int16_t id, int depth) {
        const auto o = m_vm_objects.find(id);
        if (!id || o == m_vm_objects.end() || o->second.person || depth > 4) return;
        for (const int16_t child : o->second.slot_contents) {
            if (!child || child == id) continue;
            for (size_t k = 0; k < pickables.size(); ++k) {
                if (static_cast<int16_t>(pickables[k].object_id) == child && std::find(out.begin(), out.end(), k) == out.end()) {
                    out.push_back(k);
                    break;
                }
            }
            look(child, depth + 1);
        }
    };
    look(static_cast<int16_t>(pickables[pickable].object_id), 0);
    return out;
}

void NeighborhoodView::move_lot_object(size_t pickable, const gfx::Mat4& local, int level)
{
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    auto& contents = m_lot_contents[lot];
    auto& levels = m_lot_levels[lot];
    Pickable& p = m_lot_pickables[lot][pickable];
    p.local = local;
    const gfx::Mat4 world = m_lot_world * (p.as_saved ? local * p.saved_pose : local);
    if (p.offset < contents.size()) contents[p.offset].world = world;
    if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) m_instances[instance].world = world;
    if (p.offset < levels.content_level.size()) levels.content_level[p.offset] = level;
    if (p.offset < levels.content_spots.size()) levels.content_spots[p.offset].clear();
    // (Scripts that borrow it put it back here.)
    if (const auto own = m_adopted.find(static_cast<int16_t>(p.object_id)); own != m_adopted.end()) own->second = {local, level};
    face_as_drawn(static_cast<int16_t>(p.object_id));
}

void NeighborhoodView::face_as_drawn(int16_t id)
{
    constexpr size_t kDirection = 1;
    const auto o = m_vm_objects.find(id);
    const Pickable* p = pickable_of(id);
    if (o == m_vm_objects.end() || !p) return;
    // Eighths clockwise from north (-x here; east is +y), as the lot's own are set.
    const float yaw = std::atan2(p->local.m[1], p->local.m[0]);
    const auto eighths = static_cast<int16_t>(((std::lround((kPi / 2 - yaw) / (kPi / 4)) % 8) + 8) % 8);
    if (o->second.data.size() > kDirection) o->second.data[kDirection] = eighths;
    for (const auto& [part, whole] : m_virtual_parts) {
        const auto q = whole == id ? m_vm_objects.find(part) : m_vm_objects.end();
        if (q != m_vm_objects.end() && q->second.data.size() > kDirection) q->second.data[kDirection] = eighths;
    }
    // A desk's front is where the computer on it is used from. The scripts
    // look for the computer's chair at the front of its desk: with only the
    // computer turned round, a Sim thought of a chair it couldn't find, with
    // one standing right there.
    const auto desk_follows = [&](int16_t desk_id, const VmObject& on_it) {
        constexpr uint32_t kComputers = 0x7F441294; // the scripts computers share
        if (on_it.semi_group != kComputers || on_it.data.size() <= kDirection) return;
        // (All tiles of a wide desk.)
        const auto of = m_virtual_parts.find(desk_id);
        const int16_t whole = of != m_virtual_parts.end() ? of->second : desk_id;
        for (auto& [other, object] : m_vm_objects) {
            const auto part = m_virtual_parts.find(other);
            if (other != whole && (part == m_virtual_parts.end() || part->second != whole)) continue;
            if (object.data.size() > kDirection) object.data[kDirection] = on_it.data[kDirection];
        }
    };
    if (const auto holder = m_vm_objects.find(o->second.container); o->second.container && holder != m_vm_objects.end() && !holder->second.person) {
        desk_follows(holder->first, o->second);
    }
    for (const int16_t child : o->second.slot_contents) {
        if (const auto c = m_vm_objects.find(child); child && c != m_vm_objects.end()) desk_follows(id, c->second);
    }
}

void NeighborhoodView::put_in_slot(int16_t id, int16_t holder, int slot)
{
    const auto o = m_vm_objects.find(id);
    if (o == m_vm_objects.end()) return;
    const int16_t before = o->second.container;
    if (before == holder && (!holder || o->second.container_slot == slot)) return;
    m_vm.contain(id, holder, holder ? slot : -1);
    if (before) update_holder(before), face_as_drawn(before);
    if (!holder) return;
    face_as_drawn(id);
    // "User Placement" (its function table's entry 11): what goes in a
    // counter tells the counter so.
    constexpr size_t kUserPlacement = 11;
    m_vm.run_entry(id, kUserPlacement, [](const SimAntics::PlanStep&) {});
    if (holder != before) update_holder(holder);
}

void NeighborhoodView::update_holder(int16_t id)
{
    const auto o = m_vm_objects.find(id);
    if (o == m_vm_objects.end() || o->second.person || o->second.data.empty() || m_selected < 0) return;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    if (m_script_lot != lot) {
        forget_script_objects();
        m_script_lot = lot;
    }
    // Its look now is the one it stands with; a change from it is shown.
    m_script_graphic.try_emplace(id, o->second.data[0]);
    // "Placement" (entry 9) counts what is in its slots, and a counter then
    // picks the cabinet that goes with it.
    constexpr size_t kPlacement = 9;
    m_vm.run_entry(id, kPlacement, [](const SimAntics::PlanStep&) {});
    m_vm.run_named(id, "CT - Model - Update");
    update_script_graphics();
    // A sink's hole in its counter's top.
    const Pickable* p = pickable_of(id);
    const auto holder = m_vm_objects.find(id);
    if (!p || holder == m_vm_objects.end()) return;
    std::string mask, error;
    for (const int16_t child : holder->second.slot_contents) {
        const Pickable* in = child ? pickable_of(child) : nullptr;
        const auto model = in ? m_models.load(in->resource + "_cres", error) : nullptr;
        if (model && !model->cutout.empty()) mask = model->cutout;
    }
    const size_t instance = m_lot_contents_start + p->offset;
    if (instance >= m_instances.size()) return;
    const auto recipe = m_variant_recipes.find(m_instances[instance].model);
    if (mask.empty() && (recipe == m_variant_recipes.end() || recipe->second.cutout.empty())) return;
    const VariantRecipe was = recipe != m_variant_recipes.end() ? recipe->second : VariantRecipe{};
    const int model = model_variant(p->resource + "_cres", was.keep, mask, was.materials);
    if (model < 0) return;
    m_instances[instance].model = model;
    if (auto& contents = m_lot_contents[lot]; p->offset < contents.size()) contents[p->offset].model = model;
}

} // namespace genie
