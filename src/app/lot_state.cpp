// A household's lot kept as it was left, for as long as genie runs.
//
// The game saves a lot as a Sim sets off from it (to a community lot, say)
// and reads it back when they're home. genie doesn't write lots yet, and
// read them afresh from the save each time: what had been cooked, eaten,
// bought into the fridge, broken or burnt since was undone, and so were the
// Sims' needs. So a household's lot is put aside whole when it's left (its
// objects, their scripts and its Sims with what they're doing) and picked up
// from there. Community lots start afresh each visit, as in the game.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <utility>

namespace genie {

void NeighborhoodView::send_off(int16_t sim)
{
    static constexpr uint32_t kTravelController = 0xAD522EB2;
    Walker* w = walker_by_id(static_cast<uint16_t>(sim));
    const auto me = m_vm_objects.find(sim);
    if (!w || me == m_vm_objects.end()) return;
    // The taxi it's in, whole.
    int16_t taxi = w->seated_in;
    if (const auto part = m_virtual_parts.find(taxi); part != m_virtual_parts.end()) taxi = part->second;
    if (!m_script_objects.contains(taxi)) taxi = 0;
    const auto in_taxi = [&](int16_t seat) {
        const auto part = m_virtual_parts.find(seat);
        return taxi && (seat == taxi || (part != m_virtual_parts.end() && part->second == taxi));
    };

    // What it holds doesn't come along: what scripts made goes, the lot's
    // own is back where the lot had it.
    std::vector<int16_t> held;
    for (const auto& [id, holder] : m_script_held) {
        if (holder == sim) held.push_back(id);
    }
    for (const int16_t id : held) {
        if (const auto own = m_adopted.find(id); own != m_adopted.end()) {
            const AdoptedObject at = own->second;
            m_vm.contain(id, 0, -1);
            m_script_held.erase(id);
            m_script_held_bone.erase(id);
            m_script_held_pose.erase(id);
            m_script_held_posed.erase(id);
            show_script_object_at(id, at.local, at.level);
        } else {
            m_vm.take_away(id);
        }
    }
    const auto stop = [&](Walker& x) {
        leave_seat(x);
        x.activity.reset();
        x.suspended.reset();
        x.queued.reset();
        x.later.clear();
        x.path.clear();
        x.next = 0;
        x.overlays.clear();
        x.seat_pose = nullptr;
        x.action.clear();
        x.pending_tree = 0;
        x.pending_hidden = 0;
        x.social_with = 0;
        x.autonomous = x.cancelling = x.face = false;
        x.pending_turn = 0;
    };
    stop(*w);
    // Its driver goes with it.
    for (Walker& x : m_walkers) {
        if (&x == w || x.household || !x.seated_in || !in_taxi(x.seated_in)) continue;
        stop(x);
        x.away = true;
    }
    std::vector<int16_t> gone;
    if (taxi) gone.push_back(taxi);
    for (const auto& [id, o] : m_vm_objects) {
        if (o.guid == kTravelController && m_script_objects.contains(id)) gone.push_back(id);
    }
    for (const int16_t id : gone) m_vm.take_away(id);
    m_vm.finish_removals();

    // Not in the middle of anything (its current object, and whether its
    // script may be interrupted).
    auto& person = me->second.person_data;
    for (const size_t index : {size_t{71}, size_t{80}}) {
        if (person.size() > index) person[index] = 0;
    }
    // Where it stood as the lot opened, should no taxi bring it back.
    const auto contents = m_lot_contents.find(m_lots[static_cast<size_t>(m_selected)].id);
    const size_t offset = w->instance - m_lot_contents_start;
    if (contents != m_lot_contents.end() && offset < contents->second.size()) {
        const gfx::Mat4 at = m_lot_world.inverse() * contents->second[offset].world;
        w->x = at.m[12], w->y = at.m[13], w->z = at.m[14];
        w->yaw = std::atan2(at.m[1], at.m[0]);
        w->level = m_walk_map.level_at(w->x, w->y, w->z);
    }
    w->away = false;
}

void NeighborhoodView::note_trip()
{
    if (!m_trip) return;
    m_trip->funds = m_lot_funds;
    const auto people = m_person_data.find(m_hood_folder);
    for (MovingSim& s : m_trip->sims) {
        for (const auto& [id, o] : m_vm_objects) {
            if (!o.person || o.guid != s.guid) continue;
            s.person_data = o.person_data;
            for (const size_t index : {size_t{71}, size_t{80}}) {
                if (s.person_data.size() > index) s.person_data[index] = 0;
            }
            if (o.motives_known) s.motives = o.motives;
            if (people != m_person_data.end()) people->second[s.guid] = s.person_data;
        }
    }
}

void NeighborhoodView::swap_lot_state(LotState& s)
{
    std::swap(s.objects, m_vm_objects);
    std::swap(s.walkers, m_walkers);
    std::swap(s.funds, m_lot_funds);
    std::swap(s.script_objects, m_script_objects);
    std::swap(s.script_lot, m_script_lot);
    std::swap(s.script_pickables, m_script_pickables);
    std::swap(s.script_held, m_script_held);
    std::swap(s.script_held_bone, m_script_held_bone);
    std::swap(s.script_held_posed, m_script_held_posed);
    std::swap(s.script_held_pose, m_script_held_pose);
    std::swap(s.script_graphic, m_script_graphic);
    std::swap(s.script_material, m_script_material);
    std::swap(s.looks_before, m_looks_before);
    std::swap(s.virtual_parts, m_virtual_parts);
    std::swap(s.used_objects, m_used_objects);
    std::swap(s.adopted, m_adopted);
    std::swap(s.script_places, m_script_places);
    std::swap(s.effect_bones, m_effect_bones);
    std::swap(s.effects, m_lot_fx);
    std::swap(s.arrivals, m_arrivals);
}

void NeighborhoodView::keep_lot_state()
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    if (m_trip && m_trip->at == lot.id) note_trip();
    if (lot.community || m_vm_objects.empty() || std::none_of(m_walkers.begin(), m_walkers.end(), [](const Walker& w) { return w.household; })) {
        return;
    }
    set_buy_mode(false); // (what the hand holds goes back first)
    set_build_mode(false);
    LotState s;
    s.contents_start = m_lot_contents_start;
    s.selected_sim = m_selected_sim;
    for (const auto& [key, voice] : m_script_voices) {
        if (key.ends_with("_lp")) s.sounds.push_back(key);
    }
    stop_script_sounds();
    s.run = m_vm.take_lot_run();
    swap_lot_state(s);
    log::info("Lot {} is kept as it's left: {} objects ({} made by scripts), {} Sims", lot.id, s.objects.size(), s.script_objects.size(), s.walkers.size());
    m_lot_states.insert_or_assign(lot.id, std::move(s));
}

void NeighborhoodView::restore_lot_state(const LotRecord& lot)
{
    auto kept = m_lot_states.extract(lot.id);
    if (kept.empty()) return;
    LotState& s = kept.mapped();
    forget_script_objects(); // (the last lot's)
    swap_lot_state(s);
    m_vm.put_lot_run(std::move(s.run));

    // Among the instances again, which may have shifted (a tree put down in
    // the neighborhood since).
    const auto moved = [&](size_t instance) { return instance - s.contents_start + m_lot_contents_start; };
    if (m_lot_contents_start != s.contents_start) {
        const auto rename = [&](const std::string& key) {
            // "<instance>:<effect>"
            size_t instance = 0;
            const char* end = key.data() + key.size();
            const auto [rest, error] = std::from_chars(key.data(), end, instance);
            return error == std::errc{} ? std::to_string(moved(instance)) + std::string(rest, end) : key;
        };
        std::unordered_map<std::string, std::string> bones;
        for (const auto& [key, bone] : m_effect_bones) bones[rename(key)] = bone;
        m_effect_bones = std::move(bones);
        rename_lot_effects(rename);
    }
    for (Walker& w : m_walkers) {
        w.instance = moved(w.instance);
        for (auto* activity : {&w.activity, &w.suspended}) {
            if (*activity) (*activity)->instance = moved((*activity)->instance);
        }
    }

    // Home from a trip: as the trip has left them.
    if (m_trip_over && m_trip_over->home == lot.id) {
        if (m_trip_over->funds) m_lot_funds = m_trip_over->funds;
        for (const MovingSim& sim : m_trip_over->sims) {
            for (auto& [id, o] : m_vm_objects) {
                if (!o.person || o.guid != sim.guid) continue;
                if (!sim.person_data.empty()) o.person_data = sim.person_data;
                if (sim.motives) o.motives = *sim.motives;
            }
        }
    }
    m_trip_over.reset();

    for (const Walker& w : m_walkers) {
        if (w.instance >= m_instances.size()) continue;
        m_instances[w.instance].model = w.model;
        place_walker(w);
    }
    m_selected_sim = s.selected_sim;
    for (const std::string& key : s.sounds) {
        const size_t colon = key.find(':');
        int id = 0;
        std::from_chars(key.data(), key.data() + colon, id);
        if (m_vm_objects.contains(static_cast<int16_t>(id))) script_sound(static_cast<int16_t>(id), true, key.substr(colon + 1));
    }
    set_script_globals();
    log::info("Lot {} goes on as it was left: {} objects ({} made by scripts), {} Sims", lot.id, m_vm_objects.size(), m_script_objects.size(), m_walkers.size());
}

} // namespace genie
