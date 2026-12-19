// A family moving onto a lot from the Families bin.
//
// In the game a family moved in arrives at the curb: the lot opens with the
// Sims standing on the front walk by the mailbox, ready to play. A lot saved
// by the game keeps its Sims as objects in its package; a family new to the
// lot has none there yet, so its Sims are added to the lot's contents here,
// built from their character files like any other Sim, and kept for the rest
// of the session (the move isn't written to the lot's package yet).

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>

namespace genie {

size_t NeighborhoodView::move_in_family(int32_t lot_id, const std::vector<std::filesystem::path>& characters)
{
    if (characters.empty() || m_lot_residents.contains(lot_id)) return 0;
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

    std::vector<std::filesystem::path> placed;
    std::vector<int> models;
    for (const std::filesystem::path& character : characters) {
        const int model = sim_model_id(character);
        if (model < 0) {
            log::warn("{} can't move in: no body could be built", character.stem().string());
            continue;
        }
        models.push_back(model);
        placed.push_back(character);
    }
    auto& sim_ids = m_lot_sim_ids[lot_id];
    auto& sim_files = m_lot_sim_files[lot_id];
    for (size_t i = 0; i < placed.size(); ++i) {
        const float offset = (static_cast<float>(i) - static_cast<float>(placed.size() - 1) / 2) * kSpacing;
        const gfx::Vec3 at = start + across * offset;
        gfx::ModelInstance sim;
        sim.model = models[i];
        sim.world = to_scene * gfx::Mat4::translation(at.x, at.y, at.z) * gfx::Mat4::rotation_z(yaw);
        const size_t k = contents.size();
        contents.push_back(sim);
        // No saved object yet: marked as a Sim (kept out of the lot's
        // neighborhood picture and its floors' visibility) with no object id.
        sim_ids[k] = 0;
        sim_files[k] = placed[i];
    }
    m_lot_residents[lot_id] = placed;
    log::info("{} of {} Sims move into lot {}", placed.size(), characters.size(), lot_id);
    return placed.size();
}

} // namespace genie
