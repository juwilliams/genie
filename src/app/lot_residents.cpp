// A family moving onto a lot from the Families bin.
//
// In the game a family moved in arrives at the curb: the lot opens with the
// Sims standing on the front walk by the mailbox, ready to play. A lot saved
// by the game keeps its Sims as objects in its package; a family new to the
// lot has none there yet, so its Sims are added to the lot's contents here,
// built from their character files like any other Sim (or, for Sims just
// made in Create a Sim, from the body made there), and kept for the rest of
// the session (the move isn't written to the lot's package yet).

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {

int NeighborhoodView::add_sim_model(const std::string& key, const Model& model, SimRig rig)
{
    if (auto it = m_model_ids.find(key); it != m_model_ids.end()) return it->second;
    // As sim_model_id() sets up a Sim built from a character file.
    int id = m_model_renderer.add(model);
    m_model_renderer.set_sim(id);
    if (id >= 0 && !rig.skeleton.bones.empty()) {
        if (auto anim = animation(rig.idle_animation()); anim && anim->duration_ticks > 0) {
            AnimatedSim& sim = m_animated_sims[id];
            sim.model = model;
            sim.rig = std::move(rig);
            sim.animation = std::move(anim);
            sim.phase = static_cast<float>(id % 7) * 0.53f;
            sim.height = 0;
            for (const ModelMesh& mesh : model.meshes) {
                for (size_t v = 2; v < mesh.vertices.size(); v += 8) sim.height = std::max(sim.height, mesh.vertices[v]);
            }
            if (sim.height < 0.3f) sim.height = 1.7f;
            if (auto walk = animation(sim.rig.walk_animation()); walk && walk->duration_ticks > 0 && walk->walk_speed() > 0) {
                sim.walk_speed = walk->walk_speed();
                sim.walk = std::move(walk);
            }
        }
    }
    m_model_ids[key] = id;
    return id;
}

size_t NeighborhoodView::move_in_family(int32_t lot_id, const std::vector<MovingSim>& sims)
{
    if (sims.empty() || m_lot_residents.contains(lot_id)) return 0;
    const auto record = std::find_if(m_lots.begin(), m_lots.end(), [&](const LotRecord& l) { return l.id == lot_id; });
    if (record == m_lots.end() || !record->package) return 0;
    const LotRecord& lot = *record;
    if (m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].id == lot_id) {
        log::warn("Lot {} is open: the family moves in the next time it's opened", lot_id);
        return 0;
    }

    // The lot's contents as it opens, with its mailbox.
    auto cached = m_lot_contents.find(lot_id);
    if (cached == m_lot_contents.end()) cached = m_lot_contents.emplace(lot_id, build_lot_contents(lot)).first;
    std::vector<gfx::ModelInstance>& contents = cached->second;
    const gfx::Mat4 to_scene = gfx::Mat4::game_to_view() * lot.world;
    const gfx::Mat4 to_lot = to_scene.inverse();

    // Lot space: tiles from its corner, z up. The middle of the lot, and the
    // way in from the street (from the mailbox toward the middle).
    const gfx::Vec3 middle = lot.world.inverse().project({(lot.x0 + lot.x1) / 2, (lot.y0 + lot.y1) / 2, lot.z});
    gfx::Vec3 start{middle.x, middle.y, 0};
    gfx::Vec3 in{0, 1, 0};
    if (auto mail = m_lot_mailbox.find(lot_id); mail != m_lot_mailbox.end() && mail->second < contents.size()) {
        const gfx::Mat4& m = contents[mail->second].world;
        const gfx::Vec3 box = to_lot.project({m.m[12], m.m[13], m.m[14]});
        gfx::Vec3 d{middle.x - box.x, middle.y - box.y, 0};
        const float len = std::sqrt(d.x * d.x + d.y * d.y);
        if (len > 1e-3f) in = d * (1.0f / len);
        // A step and a half in from the mailbox, on its ground.
        start = {box.x + in.x * 1.5f, box.y + in.y * 1.5f, box.z};
    } else {
        log::info("Lot {} has no mailbox: the family stands in its middle", lot_id);
    }
    // Facing the house, side by side across the walk.
    const float yaw = std::atan2(-in.x, in.y);
    const gfx::Vec3 across{in.y, -in.x, 0};
    constexpr float kSpacing = 0.8f;

    struct Placed {
        int model = -1;
        const MovingSim* sim = nullptr;
    };
    std::vector<Placed> placed;
    for (size_t i = 0; i < sims.size(); ++i) {
        const MovingSim& s = sims[i];
        int model = -1;
        if (s.body && s.rig) model = add_sim_model(std::format("moved-in:{}:{}", lot_id, i), *s.body, *s.rig);
        else if (!s.character.empty()) model = sim_model_id(s.character);
        if (model < 0) {
            log::warn("{} can't move in: no body could be built",
                !s.first_name.empty() ? s.first_name : s.character.empty() ? std::string("A Sim") : s.character.stem().string());
            continue;
        }
        placed.push_back({model, &s});
    }
    auto& sim_ids = m_lot_sim_ids[lot_id];
    auto& sim_files = m_lot_sim_files[lot_id];
    std::vector<size_t>& residents = m_lot_residents[lot_id];
    for (size_t i = 0; i < placed.size(); ++i) {
        const float offset = (static_cast<float>(i) - static_cast<float>(placed.size() - 1) / 2) * kSpacing;
        const gfx::Vec3 at = start + across * offset;
        gfx::ModelInstance sim;
        sim.model = placed[i].model;
        sim.world = to_scene * gfx::Mat4::translation(at.x, at.y, at.z) * gfx::Mat4::rotation_z(yaw);
        const size_t k = contents.size();
        contents.push_back(sim);
        // No saved object yet: marked as a Sim (kept out of the lot's
        // neighborhood picture and its floors' visibility) with no object id.
        sim_ids[k] = 0;
        if (!placed[i].sim->character.empty()) sim_files[k] = placed[i].sim->character;
        residents.push_back(k);
        m_resident_sims[lot_id][k] = *placed[i].sim;
    }
    log::info("{} of {} Sims move into lot {}", placed.size(), sims.size(), lot_id);
    return placed.size();
}

} // namespace genie
