// Lots in full detail in the neighborhood view.
//
// The game draws each lot in the neighborhood from its "imposter": a few
// 256x256 pictures of the lot pasted on boxes. Near the camera, genie draws
// the lot itself instead, from the same floors, walls, roofs, objects and
// painted ground the lot view builds, so a lot looks the same from the
// neighborhood as it does once opened. Far lots keep their imposters.

#include "app/neighborhood_view.h"

#include "content/lot_architecture.h"
#include "content/lot_terrain.h"
#include "core/log.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace genie {

namespace {

// Scene units (10 per neighborhood cell) from the camera within which a
// lot is drawn in full; beyond it the lot's imposter is drawn.
constexpr float kPreviewDistance = 1400.0f;

} // namespace

float NeighborhoodView::lot_distance(const LotRecord& lot) const
{
    const gfx::Vec3 eye = m_camera.eye();
    // The scene is mirrored along one ground axis on its way to the camera.
    const float dx = eye.x - (lot.x0 + lot.x1) * 0.5f, dy = eye.y - lot.z, dz = -eye.z - (lot.y0 + lot.y1) * 0.5f;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void NeighborhoodView::build_lot_preview(size_t index)
{
    LotPreview& preview = m_previews[index];
    const LotRecord& lot = m_lots[index];
    preview.state = LotPreview::State::Failed;
    if (!lot.package) return;
    const auto started = std::chrono::steady_clock::now();

    // What the lot view draws, with every floor, the walls up and the roofs on.
    using Clock = std::chrono::steady_clock;
    auto ms_since = [](Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); };
    auto cached = m_lot_contents.find(lot.id);
    if (cached == m_lot_contents.end()) cached = m_lot_contents.emplace(lot.id, build_lot_contents(lot)).first;
    const auto contents_ms = ms_since(started);
    keep_responsive();
    std::vector<gfx::ModelInstance> contents = cached->second;
    auto levels = m_lot_levels.find(lot.id);
    if (levels == m_lot_levels.end() || levels->second.pieces.empty()) {
        log::debug("Lot {} keeps its imposter: no floors, walls or roofs", lot.id);
        return;
    }
    const LotLevels& lv = levels->second;
    const int top = lv.levels() > 0 ? std::max(lv.ground, std::min(lv.top, lv.levels() - 1)) : 0;
    lv.apply(contents, top, WallMode::Roof, 0);
    // Sims are only drawn once their lot is open.
    if (auto sims = m_lot_sim_ids.find(lot.id); sims != m_lot_sim_ids.end()) {
        for (const auto& [k, sim] : sims->second) {
            if (k < contents.size()) contents[k].visible = false;
        }
    }
    preview.instances.clear();
    for (const gfx::ModelInstance& inst : contents) {
        if (inst.visible) preview.instances.push_back(inst);
    }
    // Nothing in a lot drawn from the neighborhood moves, so its models are
    // merged into a few draws, one per material, instead of one per part.
    const auto merge_started = Clock::now();
    preview.merged = m_model_renderer.add_merged(preview.instances, [this] { keep_responsive(); });
    const auto merge_ms = ms_since(merge_started);
    const auto ground_started = Clock::now();
    // Its lamps, which light it and what is around it at night.
    preview.lamps.clear();
    for (const gfx::ModelInstance& inst : preview.instances) {
        auto it = m_glow_points.find(inst.model);
        if (it == m_glow_points.end()) continue;
        for (const gfx::Vec3& p : it->second) preview.lamps.push_back({inst.world.project(p), 4.5f});
    }

    // The lot's own painted ground and its pools and ponds.
    std::string error;
    auto arch = lot_architecture(lot, error);
    auto ground = arch ? LotGround::load(*lot.package, error) : std::nullopt;
    if (ground) fit_new_lot_ground(lot.id, *ground);
    if (ground) {
        auto image = [this](const std::string& name) {
            gfx::LotTerrainRenderer::Image img;
            std::string e;
            if (!m_models.load_texture(name + "_txtr", img.rgba, img.width, img.height, e, nullptr)) img = {};
            return img;
        };
        auto renderer = std::make_unique<gfx::LotTerrainRenderer>();
        if (renderer->init(error)) {
            std::vector<gfx::LotTerrainRenderer::Image> paints;
            for (const std::string& p : ground->textures.paints) paints.push_back(image(p));
            const LotSurface surface = build_ground(*arch);
            renderer->set_ground(surface.vertices, surface.indices, image(ground->textures.base), paints, ground->mask_width,
                ground->mask_height, ground->masks);
            const LotSurface water = build_water(*arch, *ground);
            renderer->set_water(water.vertices, water.indices);
            if (renderer->has_ground()) preview.ground = std::move(renderer);
        }
    }
    if (!preview.ground) log::debug("Lot {} preview keeps its imposter ground: {}", lot.id, error);
    const auto ground_ms = ms_since(ground_started);
    preview.state = LotPreview::State::Built;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    log::info("Lot {} drawn in full in the neighborhood: {} models{}{}, built in {} ms (contents {} ms, merging {} ms, ground {} ms)", lot.id,
        preview.instances.size(), preview.ground ? " and its own ground" : "", preview.merged >= 0 ? ", merged" : "", ms, contents_ms, merge_ms,
        ground_ms);
}

void NeighborhoodView::update_lot_previews()
{
    if (m_previews.size() != m_lots.size()) m_previews.resize(m_lots.size());
    // One lot a frame, nearest first, while the neighborhood is being looked at.
    if (m_selected < 0) {
        size_t nearest = SIZE_MAX;
        float best = kPreviewDistance;
        for (size_t i = 0; i < m_lots.size(); ++i) {
            if (m_previews[i].state != LotPreview::State::None) continue;
            const float d = lot_distance(m_lots[i]);
            if (d < best) best = d, nearest = i;
        }
        if (nearest != SIZE_MAX) build_lot_preview(nearest);
    }
    // A lot drawn in full keeps only its imposter's ground, or none when it
    // has its own. The open lot's imposter is left to the lot view.
    for (size_t i = 0; i < m_lots.size(); ++i) {
        if (static_cast<int>(i) == m_selected || m_lots[i].instance >= m_instances.size()) continue;
        gfx::ModelInstance& imposter = m_instances[m_lots[i].instance];
        const bool full = preview_shown(i);
        imposter.ground_only = full;
        imposter.visible = !(full && m_previews[i].ground);
    }
}

bool NeighborhoodView::load_next_lot_preview()
{
    if (m_previews.size() != m_lots.size()) m_previews.resize(m_lots.size());
    for (size_t i = 0; i < m_lots.size(); ++i) {
        if (m_previews[i].state != LotPreview::State::None) continue;
        build_lot_preview(i);
        return true;
    }
    return false;
}

float NeighborhoodView::lot_previews_loaded() const
{
    if (m_lots.empty()) return 1.0f;
    size_t built = 0;
    for (size_t i = 0; i < m_previews.size() && i < m_lots.size(); ++i) built += m_previews[i].state != LotPreview::State::None;
    return static_cast<float>(built) / static_cast<float>(m_lots.size());
}

bool NeighborhoodView::preview_shown(size_t index) const
{
    return index < m_previews.size() && m_previews[index].state == LotPreview::State::Built &&
           static_cast<int>(index) != m_selected && lot_distance(m_lots[index]) < kPreviewDistance;
}

void NeighborhoodView::draw_lot_previews(const gfx::Mat4& vp, const std::vector<gfx::PointLight>& all_lamps, bool water)
{
    // By day one draw takes every lot; at night each lot is drawn with the
    // lamps nearest it.
    const bool night = !all_lamps.empty();
    if (!water) m_preview_draw.clear();
    for (size_t i = 0; i < m_previews.size(); ++i) {
        if (!preview_shown(i)) continue;
        const LotPreview& preview = m_previews[i];
        const gfx::Mat4 world = gfx::Mat4::game_to_view() * m_lots[i].world;
        if (water) {
            if (preview.ground) preview.ground->draw_water(vp, world, {m_camera.eye().x, m_camera.eye().y, -m_camera.eye().z}, m_lighting, static_cast<float>(m_animation_time));
            continue;
        }
        const LotRecord& lot = m_lots[i];
        const std::vector<gfx::PointLight> lamps =
            night ? nearest_lamps(all_lamps, {(lot.x0 + lot.x1) * 0.5f, lot.z, (lot.y0 + lot.y1) * 0.5f}) : all_lamps;
        if (preview.ground) preview.ground->draw_ground(vp, world, m_lighting, lamps);
        if (night) m_preview_draw.clear();
        const float highlight = static_cast<int>(i) == m_hovered ? 0.6f : 0.0f;
        if (preview.merged >= 0) {
            gfx::ModelInstance inst;
            inst.model = preview.merged;
            inst.highlight = highlight;
            m_preview_draw.push_back(inst);
        } else {
            for (gfx::ModelInstance inst : preview.instances) {
                inst.highlight = highlight;
                m_preview_draw.push_back(inst);
            }
        }
        if (night) m_model_renderer.draw(vp, m_preview_draw, m_lighting, lamps);
    }
    if (!water && !night && !m_preview_draw.empty()) m_model_renderer.draw(vp, m_preview_draw, m_lighting);
}

} // namespace genie
