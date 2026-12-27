// The animation lab: one Sim doing one interaction with one object, with
// what the animation system is fed and what it does drawn over the lot.
//
// Turned on from the command line: --lab alone watches whatever the Sims
// do in play, --lab "chairDining:Sit" sends a Sim to do that; or with F9 in
// any lot. Each interaction started is logged with the --lab text that runs
// it again. F10 pauses the game, F11 steps one frame while
// paused, F12 plays at a quarter of the speed. Drawn over the lot:
//
//  - the Sim's logical place and facing (green): where the game has it,
//    which every animation is played from;
//  - the current animation's anchor (yellow) and its root's path from its
//    first frame to its last (orange dots), with where the root is now (red);
//  - the object's routing slots (blue, facing ticks) and container slots
//    (magenta), where the scripts route and snap the Sim;
//  - each IK limb's goal (cyan), pole (purple) and where its end got to
//    (white): a gap between goal and end is a limb that couldn't reach.
//
// A panel lists the numbers behind them, and every animation start, snap
// and object animation is written as a JSON line to the lab log
// (--lab-log) for comparing runs.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace genie {

namespace {

constexpr float kDegrees = 57.2957795f;

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A string as a JSON string literal.
std::string quoted(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) < 0x20) {
            out += std::format("\\u{:04x}", static_cast<int>(c));
            continue;
        }
        out += c;
    }
    return out + "\"";
}

gfx::Mat4 root_transform(const RootPlacement& r) { return gfx::Mat4::translation(r.x, r.y, 0) * gfx::Mat4::rotation_z(r.yaw); }

// Lot-space place and facing of a transform (its origin, and where its +Y points).
struct Place {
    float x = 0, y = 0, yaw = 0;
};
Place place_of(const gfx::Mat4& m) { return {m.m[12], m.m[13], std::atan2(-m.m[4], m.m[5])}; }

} // namespace

void NeighborhoodView::look_closely_at(int level, const gfx::Vec3& lot_point)
{
    const gfx::Vec3 at = m_lot_world.project(lot_point);
    set_view_level(level);
    // Walls down and no roof, to see in.
    set_wall_mode(WallMode::Down);
    show_roofs(false);
    m_rig.look_at({at.x, at.y, -at.z});
    gfx::OrbitCamera goal = m_rig.goal();
    goal.distance = 7;
    goal.pitch = 0.75f;
    m_rig.fly_to(goal, true);
}

void NeighborhoodView::start_lab(LabRequest request)
{
    m_lab_shown = true;
    m_lab_events.clear();
    m_lab_cancel_on.clear();
    m_lab_cancel_left = -1;
    if (!request.cancel.empty()) {
        const auto plus = request.cancel.find('+');
        m_lab_cancel_on = lower(request.cancel.substr(0, plus));
        m_lab_cancel_delay = plus == std::string::npos ? 0.0 : std::atof(request.cancel.c_str() + plus + 1);
        log::info("Lab: cancels the interaction {:.1f} s after an animation like '{}' starts", m_lab_cancel_delay, m_lab_cancel_on);
    }
    if (!request.log_path.empty()) {
        m_lab_log.open(request.log_path, std::ios::out | std::ios::trunc);
        if (!m_lab_log) log::warn("Lab: can't write {}", request.log_path.string());
    }
    if (request.object.empty()) {
        log::info("Lab: watching every interaction (F9 hides the overlay){}", request.log_path.empty() ? "" : ", logged to " + request.log_path.string());
        return;
    }
    log::info("Lab: {} with '{}' once the lot is open", request.object, request.interaction);
    m_lab_then.assign(request.then.begin(), request.then.end());
    m_lab_sim = -1;
    m_lab_idle = 0;
    m_lab_request = std::move(request);
    m_lab_wait = 0;
}

void NeighborhoodView::lab_update()
{
    // A lab run keeps the floor the Sim is on in view (the bed may be upstairs).
    if (m_lab_follow && m_selected >= 0 && m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size()) {
        const int level = m_walkers[static_cast<size_t>(m_selected_sim)].level;
        if (level != m_view_level) set_view_level(level);
    }
    // The next request, once the Sim has done the last and has nothing
    // left to do (a couple of seconds idle).
    if (!m_lab_request && !m_lab_then.empty() && m_selected >= 0 && m_lab_sim >= 0 && static_cast<size_t>(m_lab_sim) < m_walkers.size()) {
        const Walker& w = m_walkers[static_cast<size_t>(m_lab_sim)];
        const bool idle = !w.activity && !w.walking() && !w.pending_tree && !w.queued && w.later.empty();
        m_lab_idle = idle ? m_lab_idle + 1 : 0;
        if (m_lab_idle >= 60) {
            LabRequest next;
            const std::string& what = m_lab_then.front();
            const auto colon = what.find(':');
            next.object = what.substr(0, colon);
            if (colon != std::string::npos) next.interaction = what.substr(colon + 1);
            next.sim = m_lab_sim;
            m_lab_then.pop_front();
            m_lab_idle = 0;
            log::info("Lab: next, {} with '{}'", next.object, next.interaction);
            m_lab_request = std::move(next);
            m_lab_wait = 29;
        }
    }
    if (!m_lab_request || m_selected < 0 || m_walkers.empty()) return;
    if (m_lot_intro) end_lot_intro();
    // A few frames for the lot's scripts to settle (Sims are placed, objects initialized).
    if (++m_lab_wait < 30) return;
    const LabRequest request = std::move(*m_lab_request);
    m_lab_request.reset();

    // The Sim: the one asked for, else the first adult of the family.
    int sim = request.sim;
    if (sim < 0 || static_cast<size_t>(sim) >= m_walkers.size()) {
        sim = -1;
        for (size_t i = 0; i < m_walkers.size() && sim < 0; ++i) {
            const auto it = m_animated_sims.find(m_walkers[i].model);
            if (m_walkers[i].household && it != m_animated_sims.end() && it->second.rig.age == 'a') sim = static_cast<int>(i);
        }
        if (sim < 0) sim = 0;
    }
    select_sim(sim);
    m_lab_sim = sim;
    m_lab_follow = true;

    // The object: the first whose model name has the text asked for (or the
    // n-th, "chairDining#2"), case aside.
    std::string want = lower(request.object);
    int nth = 0;
    if (const auto hash = want.find('#'); hash != std::string::npos) {
        nth = std::atoi(want.c_str() + hash + 1);
        want.resize(hash);
    }
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    std::optional<size_t> object;
    for (size_t k = 0; k < pickables.size() && !object; ++k) {
        if (lower(pickables[k].resource).find(want) != std::string::npos && nth-- == 0) object = k;
    }
    if (!object) {
        log::warn("Lab: no object like '{}' on this lot; its objects are:", request.object);
        for (const Pickable& p : pickables) log::warn("  {}", p.resource);
        return;
    }
    const Pickable& p = pickables[*object];
    lab_note("lab", std::format("\"object\":{},\"interaction\":{},\"sim\":{}", quoted(p.resource), quoted(request.interaction), sim),
        std::format("{} -> {}", p.resource, request.interaction));

    look_closely_at(m_walkers[static_cast<size_t>(sim)].level, {p.local.m[12], p.local.m[13], p.local.m[14] + 0.5f});

    // Its interaction, by name (or the first that starts with it).
    const auto entries = menu_of(p, 'a');
    const MenuEntry* chosen = nullptr;
    for (const MenuEntry& e : entries) {
        if (lower(e.name) == lower(request.interaction)) chosen = &e;
    }
    for (const MenuEntry& e : entries) {
        if (!chosen && lower(e.name).starts_with(lower(request.interaction))) chosen = &e;
    }
    if (!chosen) {
        // Entries a check offers by name (the fridge's "Have a Snack.../Juice"):
        // run the checks, as the pie menu does, and match their names or
        // their last part ("Juice").
        const auto me = m_vm_objects.find(static_cast<int16_t>(m_walkers[static_cast<size_t>(sim)].object_id));
        const auto owner = m_vm_objects.find(static_cast<int16_t>(p.object_id));
        std::vector<std::string> offered;
        if (me != m_vm_objects.end() && owner != m_vm_objects.end() && owner->second.guid) {
            set_script_globals();
            const std::string want_action = lower(request.interaction);
            for (const MenuEntry& e : entries) {
                if (!e.guard) continue;
                m_vm.action_strings.clear();
                VmObject asking = me->second; // checks don't keep what they change
                if (m_vm.run(e.guard, asking, owner->second, owner->second.id) == SimAntics::Result::False) continue;
                for (const SimAntics::ActionString& a : m_vm.action_strings) {
                    const std::string shown = offered_name(a, static_cast<int16_t>(m_walkers[static_cast<size_t>(sim)].object_id));
                    offered.push_back(shown);
                    const std::string n = lower(shown);
                    const auto slash = n.rfind('/');
                    if (n != want_action && (slash == std::string::npos || n.substr(slash + 1) != want_action)) continue;
                    log::info("Lab: Sim {} goes to {} for '{}' (action tree 0x{:04X})", sim, p.resource, shown, e.action);
                    go_to_object(*object, shown, e.action, sim, std::vector<int16_t>(a.args.begin(), a.args.end()));
                    return;
                }
            }
            m_vm.action_strings.clear();
        }
        log::warn("Lab: {} has no interaction '{}'; it has:", p.resource, request.interaction);
        for (const MenuEntry& e : entries) {
            if (!e.named_by_check) log::warn("  {}", e.name);
        }
        for (const std::string& name : offered) log::warn("  {}", name);
        return;
    }
    log::info("Lab: Sim {} goes to {} for '{}' (action tree 0x{:04X})", sim, p.resource, chosen->name, chosen->action);
    go_to_object(*object, chosen->name, chosen->action, sim);
}

double NeighborhoodView::lab_time_step(double sim_dt)
{
    if (m_lab_paused) {
        if (m_lab_steps <= 0) return 0;
        --m_lab_steps;
        return 1.0 / 30.0;
    }
    const double step = m_lab_slow ? sim_dt * 0.25 : sim_dt;
    if (m_lab_cancel_left >= 0 && (m_lab_cancel_left -= step) < 0) {
        m_lab_cancel_on.clear();
        lab_note("cancel", std::format("\"sim\":{}", m_selected_sim), "cancelled from the queue");
        cancel_action(0);
    }
    return step;
}

bool NeighborhoodView::lab_key(uint32_t key)
{
    if (m_selected < 0) return false;
    switch (key) {
    case SDLK_F9: m_lab_shown = !m_lab_shown; return true;
    case SDLK_F10:
        m_lab_paused = !m_lab_paused;
        m_lab_steps = 0;
        if (m_lab_paused) m_lab_shown = true;
        return true;
    case SDLK_F11:
        m_lab_paused = true;
        m_lab_shown = true;
        ++m_lab_steps;
        return true;
    case SDLK_F12: m_lab_slow = !m_lab_slow; return true;
    default: return false;
    }
}

void NeighborhoodView::lab_note(const std::string& kind, const std::string& fields, const std::string& text)
{
    const double t = m_clock.minutes();
    if (m_lab_log.is_open()) {
        m_lab_log << std::format("{{\"t\":{:.2f},\"kind\":{}{}{}}}\n", t, quoted(kind), fields.empty() ? "" : ",", fields);
        m_lab_log.flush();
    }
    m_lab_events.push_back(std::format("{}: {}", kind, text));
    if (m_lab_events.size() > 10) m_lab_events.erase(m_lab_events.begin());
}

void NeighborhoodView::lab_interaction_started(const Walker& w, const Pickable& p, const std::string& action)
{
    if (!m_lab_shown && !m_lab_log.is_open()) return;
    // Its name as --lab finds it: the n-th object whose model name has this one's.
    const std::string name = lower(p.resource);
    int nth = 0;
    for (const Pickable& q : m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id]) {
        if (&q == &p) break;
        if (lower(q.resource).find(name) != std::string::npos) ++nth;
    }
    const std::string again = nth ? std::format("{}#{}:{}", p.resource, nth, action) : std::format("{}:{}", p.resource, action);
    lab_note("interaction",
        std::format("\"sim\":{},\"object\":{},\"object_id\":{},\"interaction\":{},\"lab\":{}", w.object_id, quoted(p.resource), p.object_id,
            quoted(action), quoted(again)),
        std::format("{} on {} (--lab \"{}\")", action, p.resource, again));
}

void NeighborhoodView::lab_animation_started(const Walker& w, const std::string& name, const gfx::Mat4& root_before, bool layered)
{
    if (!m_lab_cancel_on.empty() && m_lab_cancel_left < 0 && lower(name).find(m_lab_cancel_on) != std::string::npos) {
        m_lab_cancel_left = m_lab_cancel_delay;
    }
    const bool swept = m_sweep && m_sweep->sim >= 0 && &w == &m_walkers[static_cast<size_t>(m_sweep->sim)];
    if (!m_lab_shown && !m_lab_log.is_open() && !swept) return;
    const Activity& a = *w.activity;
    if (layered) {
        lab_note("layer", std::format("\"sim\":{},\"anim\":{}", w.object_id, quoted(name)), name + " (over the last pose)");
        return;
    }
    const auto sim = m_animated_sims.find(w.model);
    if (sim == m_animated_sims.end() || !a.animation) return;
    const Animation& anim = *a.animation;
    RootPlacement start = root_placement(sim->second.rig.skeleton, anim, 0);
    RootPlacement end = root_placement(sim->second.rig.skeleton, anim, static_cast<float>(anim.duration_ticks));
    if (a.mirrored) start = mirrored(start), end = mirrored(end);
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const Place anchor = place_of(to_lot * a.anchor);
    const Place before = place_of(to_lot * root_before);
    const Place s = place_of(to_lot * a.anchor * root_transform(start));
    const Place e = place_of(to_lot * a.anchor * root_transform(end));
    const float jump = std::hypot(s.x - before.x, s.y - before.y);
    const float turn = std::remainder(s.yaw - before.yaw, 6.28318531f);
    // (A social's parts are all played from where the two stand, and what's
    // known of before each is that, not the last one's end.)
    const bool social = a.with_sim && !a.thread;
    if (swept && !social && (jump > 0.35f || std::fabs(turn) > 0.8f)) {
        sweep_note("jumps as an animation starts", std::format("{} {:.1f} tiles, {:.0f} degrees", name, jump, turn * kDegrees));
    }
    lab_note("anim",
        std::format("\"sim\":{},\"anim\":{},\"mirrored\":{},\"scripted\":{},\"seated_in\":{},\"anchor\":[{:.3f},{:.3f},{:.1f}],"
                    "\"root_start\":[{:.3f},{:.3f},{:.1f}],\"root_end\":[{:.3f},{:.3f},{:.1f}],\"start_in_anim\":[{:.3f},{:.3f},{:.1f}],"
                    "\"end_in_anim\":[{:.3f},{:.3f},{:.1f}],\"root_before\":[{:.3f},{:.3f},{:.1f}],\"jump\":{:.3f},\"turn\":{:.1f},"
                    "\"heading_offset\":{:.1f},\"seconds\":{:.2f}",
            w.object_id, quoted(name), a.mirrored, a.thread && !a.thread->done, w.seated_in, anchor.x, anchor.y, anchor.yaw * kDegrees,
            s.x, s.y, s.yaw * kDegrees, e.x, e.y, e.yaw * kDegrees, start.x, start.y, start.yaw * kDegrees, end.x, end.y,
            end.yaw * kDegrees, before.x, before.y, before.yaw * kDegrees, jump, turn * kDegrees, anim.heading_offset * kDegrees,
            anim.seconds()),
        std::format("{}{} starts {:.2f} m / {:.0f} deg from where she was", name, a.mirrored ? " (mirrored)" : "", jump, turn * kDegrees));
    if (jump > 0.15f || std::fabs(turn) > 0.35f) {
        log::info("Lab: {} starts {:.2f} m and {:.0f} degrees from where the Sim was", name, jump, turn * kDegrees);
    }
}

void NeighborhoodView::lab_snapped(const Walker& w, int16_t object, int slot, float from_x, float from_y, float from_yaw)
{
    if (!m_lab_shown && !m_lab_log.is_open()) return;
    lab_note("snap",
        std::format("\"sim\":{},\"object\":{},\"slot\":{},\"from\":[{:.3f},{:.3f},{:.1f}],\"to\":[{:.3f},{:.3f},{:.1f}]", w.object_id, object,
            slot, from_x, from_y, from_yaw * kDegrees, w.x, w.y, w.yaw * kDegrees),
        std::format("into {} slot {}: ({:.2f}, {:.2f}) {:.0f} deg", object, slot, w.x, w.y, w.yaw * kDegrees));
}

void NeighborhoodView::lab_object_animation(size_t offset, const std::string& resource, const std::string& name, bool played, bool loop,
    bool mirrored)
{
    if (!m_lab_shown && !m_lab_log.is_open()) return;
    lab_note("object",
        std::format("\"offset\":{},\"resource\":{},\"anim\":{},\"played\":{},\"loop\":{},\"mirrored\":{}", offset, quoted(resource),
            quoted(name), played, loop, mirrored),
        std::format("{} {}{}{}", resource, name, mirrored ? " (mirrored)" : "", played ? "" : " NOT PLAYED"));
}

NeighborhoodView::LabOverlay NeighborhoodView::lab_overlay(int width, int height)
{
    LabOverlay out;
    if (!m_lab_shown || m_selected < 0) return out;
    const float fw = static_cast<float>(width), fh = static_cast<float>(height);
    // World point -> window pixels; none behind the camera.
    auto screen = [&](const gfx::Vec3& world) -> std::optional<std::array<float, 2>> {
        const float* m = m_lab_vp.m;
        const float cw = m[3] * world.x + m[7] * world.y + m[11] * world.z + m[15];
        if (cw <= 1e-4f) return std::nullopt;
        const gfx::Vec3 ndc = m_lab_vp.project(world);
        return std::array<float, 2>{(ndc.x + 1) * 0.5f * fw, (1 - ndc.y) * 0.5f * fh};
    };
    auto lot = [&](float x, float y, float z) { return screen(m_lot_world.project({x, y, z})); };
    using Color = std::array<uint8_t, 4>;
    auto mark = [&](const std::optional<std::array<float, 2>>& at, Color c, float size, std::string label = {}) {
        if (at) out.marks.push_back({(*at)[0], (*at)[1], size, c, std::move(label)});
    };
    auto line = [&](const std::optional<std::array<float, 2>>& a, const std::optional<std::array<float, 2>>& b, Color c, bool dotted = false) {
        if (a && b) out.lines.push_back({(*a)[0], (*a)[1], (*b)[0], (*b)[1], c, dotted});
    };
    // A place with a tick the way it faces (`yaw` turning +Y), `len` long.
    auto facing = [&](float x, float y, float z, float yaw, Color c, float size, float len, std::string label = {}) {
        const auto at = lot(x, y, z);
        mark(at, c, size, std::move(label));
        line(at, lot(x - std::sin(yaw) * len, y + std::cos(yaw) * len, z), c);
    };
    const Color green{60, 230, 90, 255}, yellow{250, 220, 40, 255}, orange{255, 150, 30, 255}, red{240, 50, 50, 255},
        blue{70, 140, 255, 255}, magenta{230, 70, 230, 255}, cyan{40, 230, 230, 255}, purple{160, 90, 255, 255}, white{255, 255, 255, 255};

    const auto now = std::format("Lab  {}{}   F9 overlay  F10 pause  F11 step  F12 slow", m_lab_paused ? "PAUSED" : "running",
        m_lab_slow ? " (1/4 speed)" : "");
    out.text.push_back(now);
    if (m_selected_sim < 0 || static_cast<size_t>(m_selected_sim) >= m_walkers.size()) {
        out.text.push_back("Pick a Sim to see its animation.");
        return out;
    }
    const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
    const float z = w.z;
    facing(w.x, w.y, z, w.yaw, green, 9, 0.5f, "Sim");
    out.text.push_back(std::format("Sim {} at ({:.2f}, {:.2f}) facing {:.0f}{}{}", w.object_id, w.x, w.y, w.yaw * kDegrees,
        w.pending_turn != 0 ? std::format(", turn to come {:.0f}", -w.pending_turn * kDegrees) : "",
        w.seated_in ? std::format(", seated in {}", w.seated_in) : ""));

    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    if (w.activity) {
        const Activity& a = *w.activity;
        out.text.push_back(std::format("Doing '{}' (tree 0x{:04X}){}{}{}", a.name, a.tree, a.thread && !a.thread->done ? ", script running" : "",
            a.getting_out ? ", getting out" : "", a.routing ? ", routing" : ""));
        // The object: its place, routing slots and container slots.
        int16_t object_id = a.animating;
        if (!object_id && a.object < pickables.size()) object_id = static_cast<int16_t>(pickables[a.object].object_id);
        if (const Pickable* p = pickable_of(object_id)) {
            const float oz = p->local.m[14];
            const Place op = place_of(p->local);
            facing(op.x, op.y, oz, op.yaw, white, 7, 0.4f, p->resource);
            out.text.push_back(std::format("Object {} {} at ({:.2f}, {:.2f}) facing {:.0f}", object_id, p->resource, op.x, op.y, op.yaw * kDegrees));
            const auto o = m_vm_objects.find(object_id);
            const ObjectDefinition* def = o != m_vm_objects.end() ? m_definitions.find(o->second.guid) : nullptr;
            if (def) {
                const auto& routing = m_behaviors.slots(def->group, def->fields[20], 3);
                for (size_t k = 0; k < routing.size(); ++k) {
                    for (const SlotSpot& s : slot_spots(*p, routing[k])) {
                        facing(s.x, s.y, oz, s.yaw.value_or(0), blue, 6, s.yaw ? 0.3f : 0, std::format("r{}", k));
                    }
                }
                const size_t containers = m_behaviors.slots(def->group, def->fields[20], 0).size();
                for (size_t k = 0; k < containers && k < 8; ++k) {
                    if (const auto seat = slot_seat(object_id, static_cast<int>(k))) {
                        facing((*seat)[0], (*seat)[1], oz + 0.45f, (*seat)[2], magenta, 6, 0.3f, std::format("c{}", k));
                    }
                }
            }
        }
        // The animation: its anchor, its root's path, where the root is now.
        if (a.animation) {
            const Animation& anim = *a.animation;
            const auto sim = m_animated_sims.find(w.model);
            const gfx::Mat4 to_lot = m_lot_world.inverse();
            const Place anchor = place_of(to_lot * a.anchor);
            facing(anchor.x, anchor.y, z, anchor.yaw, yellow, 8, 0.4f, "anchor");
            const double length = std::max(anim.seconds(), 1e-3f);
            out.text.push_back(std::format("Animation {}{}  {:.2f} / {:.2f} s (frame {} of {}){}{}", a.animation_name, a.mirrored ? " (mirrored)" : "",
                std::min(a.time, length), length, static_cast<int>(std::min(a.time, length) * 30), static_cast<int>(length * 30),
                a.looping ? ", looping" : "", a.holding ? ", holds its last pose" : ""));
            out.text.push_back(std::format("  played from ({:.2f}, {:.2f}) facing {:.0f}; heading offset {:.0f}", anchor.x, anchor.y,
                anchor.yaw * kDegrees, anim.heading_offset * kDegrees));
            if (sim != m_animated_sims.end() && anim.moves_sim_root()) {
                const SimSkeleton& skeleton = sim->second.rig.skeleton;
                std::optional<std::array<float, 2>> last;
                const int samples = 24;
                RootPlacement first, final;
                for (int i = 0; i <= samples; ++i) {
                    const float tick = static_cast<float>(anim.duration_ticks) * static_cast<float>(i) / samples;
                    RootPlacement r = root_placement(skeleton, anim, tick);
                    if (!r.found) break;
                    if (a.mirrored) r = mirrored(r);
                    if (i == 0) first = r;
                    final = r;
                    const Place at = place_of(to_lot * a.anchor * root_transform(r));
                    const auto pt = lot(at.x, at.y, z);
                    line(last, pt, orange, true);
                    last = pt;
                }
                if (first.found) {
                    const Place s = place_of(to_lot * a.anchor * root_transform(first));
                    const Place e = place_of(to_lot * a.anchor * root_transform(final));
                    facing(s.x, s.y, z, s.yaw, orange, 7, 0.3f, "start");
                    facing(e.x, e.y, z, e.yaw, orange, 7, 0.3f, "end");
                    out.text.push_back(std::format("  root starts ({:+.2f}, {:+.2f}) {:+.0f} from the anchor, ends ({:+.2f}, {:+.2f}) {:+.0f}",
                        first.x, first.y, first.yaw * kDegrees, final.x, final.y, final.yaw * kDegrees));
                    out.text.push_back(std::format("  in the lot: starts ({:.2f}, {:.2f}) facing {:.0f}, ends ({:.2f}, {:.2f}) facing {:.0f}", s.x,
                        s.y, s.yaw * kDegrees, e.x, e.y, e.yaw * kDegrees));
                }
                const Place root = place_of(to_lot * sim_root_world(w));
                facing(root.x, root.y, z, root.yaw, red, 8, 0.35f, "root");
            } else {
                out.text.push_back("  (moves the body only; played over the last pose)");
            }
            // The plan's steps, the current one marked.
            for (size_t i = 0; i < a.plan.steps.size() && i < 8; ++i) {
                const auto& st = a.plan.steps[i];
                out.text.push_back(std::format("  {} {}{}{}", i == a.step ? ">" : " ", st.sim_animation.empty() ? "(object only)" : st.sim_animation,
                    st.object_animation.empty() ? "" : "  + object " + st.object_animation, st.mirrored ? "  mirrored" : ""));
            }
        }
    } else {
        out.text.push_back(w.walking() ? "Walking" : "Idle");
    }
    // The IK limbs: goal, pole and where the end got to, in the animation's space.
    if (const auto sim = m_animated_sims.find(w.model); sim != m_animated_sims.end()) {
        const AnimatedSim& s = sim->second;
        for (const IkTrace& t : s.ik_trace) {
            auto at = [&](const std::array<float, 3>& p) {
                return screen(s.ik_space.project({s.ik_mirrored ? -p[0] : p[0], p[1], p[2]}));
            };
            const auto goal = at(t.goal), reached = at(t.reached);
            // The limb is solved in the animation's own space and the pose
            // mirrored after: a mirrored animation's r_hand goal ends up
            // on the left hand, so it is labelled with the bone it lands on.
            mark(goal, cyan, 7, s.ik_mirrored ? mirrored_bone(t.end) : t.end);
            mark(reached, white, 4);
            line(goal, reached, red);
            if (t.has_pole) {
                mark(at(t.pole), purple, 5);
                line(at(t.pole), reached, purple, true);
            }
            const float miss = std::hypot(t.goal[0] - t.reached[0], t.goal[1] - t.reached[1], t.goal[2] - t.reached[2]);
            out.text.push_back(std::format("IK {}{}: goal ({:.2f}, {:.2f}, {:.2f}){}  misses by {:.3f}", t.end,
                s.ik_mirrored ? " (mirrored onto " + mirrored_bone(t.end) + ")" : std::string(), t.goal[0], t.goal[1], t.goal[2],
                t.has_pole ? std::format(", pole ({:.2f}, {:.2f}, {:.2f})", t.pole[0], t.pole[1], t.pole[2]) : "", miss));
        }
    }
    // Objects playing their own animations.
    if (m_selected >= 0) {
        const uint64_t lot_key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32;
        for (const auto& [key, ao] : m_animated_objects) {
            if ((key & 0xFFFFFFFF00000000ull) != lot_key || !ao.animation) continue;
            const double length = std::max(ao.animation->seconds(), 1e-3f);
            out.text.push_back(std::format("Object anim {} {:.2f} / {:.2f} s{}{}{}", ao.name, std::min(ao.time, length), length,
                ao.loop ? " looping" : "", ao.mirrored ? " mirrored" : "", ao.settled ? " (done)" : ""));
        }
    }
    out.text.push_back("Recent:");
    for (const std::string& e : m_lab_events) out.text.push_back("  " + e);
    return out;
}

} // namespace genie
