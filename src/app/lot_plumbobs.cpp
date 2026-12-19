// Plumbobs over the neighborhood's lived-in lots.
//
// In the game's neighborhood view every lot a family lives on has a big
// green plumbob floating over its house, turning slowly, so the played
// households stand out from empty and community lots. The same plumbob
// model as over the picked Sim in live mode is used, scaled up, glowing by
// itself, over the middle of the lot just above its roof.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

// How tall a lot's plumbob stands, and how far over the lot's highest point
// it floats, in game units (a lot tile is one; a neighborhood cell ten).
constexpr float kLotPlumbobHeight = 6.25f;
constexpr float kLotPlumbobGap = 1.0f;

} // namespace

bool NeighborhoodView::load_plumbob()
{
    if (m_plumbob_model >= 0) return true;
    if (m_plumbob_height < 0) return false; // tried before: there isn't one
    std::string error;
    auto bob = m_models.load("plumbob_cres", error);
    if (!bob) {
        log::warn("No plumbob: {}", error);
        m_plumbob_height = -1;
        return false;
    }
    m_plumbob_model = m_model_renderer.add(*bob);
    m_plumbob_base = 1e9f;
    float top = -1e9f;
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (const ModelMesh& mesh : bob->meshes) {
        for (size_t v = 0; v + 2 < mesh.vertices.size(); v += 8) {
            m_plumbob_base = std::min(m_plumbob_base, mesh.vertices[v + 2]);
            top = std::max(top, mesh.vertices[v + 2]);
            for (int k = 0; k < 2; ++k) {
                lo[k] = std::min(lo[k], mesh.vertices[v + k]);
                hi[k] = std::max(hi[k], mesh.vertices[v + k]);
            }
        }
    }
    if (m_plumbob_base > 1e8f) m_plumbob_base = 0;
    m_plumbob_height = top > m_plumbob_base ? top - m_plumbob_base : 0.5f;
    // Spun about its own middle, wherever the model has it.
    if (lo[0] <= hi[0]) m_plumbob_middle = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, 0};
    log::debug("Plumbob middle ({:.2f}, {:.2f}), base {:.2f}, height {:.2f}", m_plumbob_middle.x, m_plumbob_middle.y,
        m_plumbob_base, m_plumbob_height);
    return m_plumbob_model >= 0;
}

void NeighborhoodView::update_lot_plumbobs(double dt)
{
    m_lot_plumbobs.clear();
    // Only over the neighborhood: an open lot shows the picked Sim's instead.
    if (m_selected >= 0 || m_family_lots.empty() || !load_plumbob()) return;
    m_lot_plumbob_spin += static_cast<float>(dt) * 1.2f;
    const float scale = kLotPlumbobHeight / std::max(m_plumbob_height, 0.01f);
    gfx::Mat4 grow;
    grow.m[0] = grow.m[5] = grow.m[10] = scale;
    for (const LotRecord& lot : m_lots) {
        if (std::find(m_family_lots.begin(), m_family_lots.end(), lot.id) == m_family_lots.end()) continue;
        // Each bobs a little, out of step with its neighbours.
        const float phase = static_cast<float>(lot.id % 13) * 0.7f;
        const float z = lot.top + kLotPlumbobGap + 0.3f * std::sin(m_lot_plumbob_spin * 1.3f + phase);
        gfx::ModelInstance bob;
        bob.model = m_plumbob_model;
        // It shines by itself, brighter than the lit world around it, with a slow pulse.
        bob.glow = 2.2f + 0.35f * std::sin(m_lot_plumbob_spin * 2.0f + phase);
        bob.world = gfx::Mat4::game_to_view() * gfx::Mat4::translation((lot.x0 + lot.x1) / 2, (lot.y0 + lot.y1) / 2, z) *
                    gfx::Mat4::rotation_z(m_lot_plumbob_spin + phase) * grow *
                    gfx::Mat4::translation(-m_plumbob_middle.x, -m_plumbob_middle.y, -m_plumbob_base);
        m_lot_plumbobs.push_back(bob);
    }
}

} // namespace genie
