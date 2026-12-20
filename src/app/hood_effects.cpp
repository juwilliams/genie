// The neighborhood's Swarm effects: what its Effects decorations play.
// Each such decoration's model carries an "EffectsList" naming effects and
// the slots they play at; its own meshes are only a marker, left out where
// it stands (see model_id) and shown under the mouse while it's put down.

#include "app/effects_player.h"
#include "app/neighborhood_view.h"
#include "content/hash.h"
#include "content/resource_key.h"
#include "core/log.h"
#include "gfx/particle_renderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace genie {

namespace {
constexpr uint32_t kEffectsGroup = 0xEA5118B1;
constexpr float kPi = 3.14159265f;
} // namespace

struct HoodEffects {
    bool tried = false;
    std::unique_ptr<EffectsPlayer> player;
    // What plays for each decoration (by its index in m_hood_decos).
    struct Deco {
        uint32_t guid = 0;
        float x = 0, y = 0, z = 0, rotation = 0;
        bool shown = false;
        std::vector<int> ids;
    };
    std::vector<Deco> decos;
    // Decoration kinds that play effects: their model (null: none).
    std::unordered_map<uint32_t, std::shared_ptr<const Model>> models;
    gfx::ParticleRenderer renderer;
    bool renderer_failed = false;
    // This frame's drawing.
    std::vector<FxSprite> sprites;
    std::vector<FxDecalDraw> decals;
    std::vector<FxModelDraw> model_draws;
    std::vector<gfx::ModelInstance> instances;
    std::vector<gfx::ParticleQuad> quads;
};

int NeighborhoodView::decoration_ghost_model(const std::string& cres_name)
{
    std::string error;
    auto model = m_models.load(cres_name, error);
    if (model && !model->effects.empty()) return model_id(cres_name + "#marker");
    return model_id(cres_name);
}

void NeighborhoodView::update_hood_effects(double dt)
{
    if (!m_hood_fx) m_hood_fx = std::make_shared<HoodEffects>();
    HoodEffects& fx = *m_hood_fx;
    if (!fx.tried) {
        fx.tried = true;
        std::string error;
        const ResourceKey key{type_ids::EffectsDirectory, kEffectsGroup, 1, 0};
        auto data = m_resources.read(key, error);
        auto dir = data ? EffectsDirectory::parse(*data, error) : std::nullopt;
        if (!dir) {
            log::warn("Effects unavailable: {}", error);
            return;
        }
        log::info("Effects: {} visual effects, {} particle systems", dir->visuals.size(), dir->particles.size());
        fx.player = std::make_unique<EffectsPlayer>(std::make_shared<const EffectsDirectory>(std::move(*dir)), 0x5EED);
        fx.player->set_ground([this](float x, float y) { return ground_height(m_site_map, x, y); });
    }
    if (!fx.player) return;
    fx.player->set_water_level(m_site_map.sea_level);

    // The model an Effects decoration kind shows, if it plays effects.
    auto effects_model = [&](uint32_t guid) -> const Model* {
        auto it = fx.models.find(guid);
        if (it == fx.models.end()) {
            std::string name;
            if (auto o = m_objects.find(guid); o != m_objects.end()) name = o->second;
            else if (const DecorationItem* item = deco_item(guid)) name = item->model + "_cres";
            std::shared_ptr<const Model> model;
            std::string error;
            if (!name.empty()) model = m_models.load(name, error);
            if (model && model->effects.empty()) model.reset();
            it = fx.models.emplace(guid, std::move(model)).first;
        }
        return it->second.get();
    };

    // Each decoration that plays effects plays them while it's shown where
    // it is: put down, moved, taken away, a neighborhood opened.
    if (fx.decos.size() > m_hood_decos.size()) {
        for (size_t i = m_hood_decos.size(); i < fx.decos.size(); ++i) {
            for (int id : fx.decos[i].ids) fx.player->stop(id);
        }
    }
    fx.decos.resize(m_hood_decos.size());
    for (size_t i = 0; i < m_hood_decos.size(); ++i) {
        const HoodDecoration& d = m_hood_decos[i];
        HoodEffects::Deco& s = fx.decos[i];
        const bool shown = !d.removed && d.instance < m_instances.size() && m_instances[d.instance].visible;
        if (s.guid == d.guid && s.shown == shown && s.x == d.x && s.y == d.y && s.z == d.z && s.rotation == d.rotation) continue;
        for (int id : s.ids) fx.player->stop(id);
        s = {d.guid, d.x, d.y, d.z, d.rotation, shown, {}};
        if (!shown) continue;
        const Model* model = effects_model(d.guid);
        if (!model) continue;
        const DecorationItem* item = deco_item(d.guid);
        const bool on_water = item && item->surface == 1;
        const gfx::Mat4 base = gfx::Mat4::translation(d.x, d.y, d.z) * gfx::Mat4::rotation_z(d.rotation * kPi / 180.0f);
        for (const auto& [slot, effect] : model->effects) {
            std::string key = slot;
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            gfx::Mat4 at = base;
            if (auto n = model->nodes.find(key); n != model->nodes.end()) {
                const auto& t = n->second;
                at = base * gfx::Mat4::translation(t.t[0], t.t[1], t.t[2]) * gfx::Mat4::rotation(t.q[0], t.q[1], t.q[2], t.q[3]);
            }
            const int id = fx.player->start(effect, at, on_water);
            if (id < 0) log::debug("Effect {} unknown", effect);
            else s.ids.push_back(id);
        }
    }
    // They play while the neighborhood is seen.
    if (m_selected < 0) fx.player->update(static_cast<float>(dt));
}

void NeighborhoodView::draw_hood_effects(const gfx::Mat4& vp, bool particles)
{
    if (!m_hood_fx || !m_hood_fx->player || m_selected >= 0) return;
    HoodEffects& fx = *m_hood_fx;
    const gfx::Mat4 to_view = gfx::Mat4::game_to_view();
    // Clip space from the game's: its rows give the camera's axes there.
    const gfx::Mat4 clip = vp * to_view;
    auto row = [&](int r) { return gfx::Vec3{clip.m[r], clip.m[4 + r], clip.m[8 + r]}; };

    if (!particles) {
        // The models effects show (boats, balloons) are drawn with the scene.
        fx.sprites.clear();
        fx.decals.clear();
        fx.model_draws.clear();
        fx.player->collect(gfx::normalize(row(0)), gfx::normalize(row(1)), fx.sprites, fx.decals, fx.model_draws);
        fx.instances.clear();
        for (const auto& m : fx.model_draws) {
            const int id = model_id(m.model);
            if (id >= 0) fx.instances.push_back({id, to_view * m.world});
        }
        if (!fx.instances.empty()) m_model_renderer.draw(vp, fx.instances, m_lighting);
        return;
    }

    if (!fx.renderer.ready()) {
        if (fx.renderer_failed) return;
        std::string error;
        if (!fx.renderer.init(error)) {
            fx.renderer_failed = true;
            log::warn("Effects can't be drawn: {}", error);
            return;
        }
        fx.renderer.set_texture_loader([this](const std::string& name, std::vector<uint8_t>& rgba, int& w, int& h) {
            std::string e;
            if (m_models.load_texture(name + "_txtr", rgba, w, h, e)) return true;
            log::debug("Effect texture {} unavailable: {}", name, e);
            return false;
        });
    }
    const gfx::Vec3 depth_axis = row(3);
    const float depth_base = clip.m[15];
    auto depth_of = [&](const gfx::Vec3& p) { return gfx::dot(depth_axis, p) + depth_base; };

    fx.quads.clear();
    // Decals first, laid over the ground (a grid that follows its rise and fall).
    std::vector<gfx::ParticleQuad> decal_quads;
    for (const auto& d : fx.decals) {
        const unsigned tex = fx.renderer.texture(d.texture);
        if (!tex) continue;
        constexpr int kSteps = 6;
        const float c = std::cos(d.rotation), s = std::sin(d.rotation);
        auto corner = [&](int i, int j) {
            const float u = static_cast<float>(i) / kSteps, v = static_cast<float>(j) / kSteps;
            const float lx = (u - 0.5f) * d.size, ly = (0.5f - v) * d.size;
            const float x = d.center.x + lx * c - ly * s, y = d.center.y + lx * s + ly * c;
            const float z = std::max(ground_height(m_site_map, x, y), d.center.z - 1.0f) + 0.25f;
            gfx::ParticleVertex out{x, y, z, u * d.repeat + d.offset[0], v * d.repeat + d.offset[1], d.color[0], d.color[1], d.color[2], d.color[3]};
            return out;
        };
        for (int j = 0; j < kSteps; ++j) {
            for (int i = 0; i < kSteps; ++i) {
                gfx::ParticleQuad q;
                q.texture = tex;
                q.v[0] = corner(i, j);
                q.v[1] = corner(i + 1, j);
                q.v[2] = corner(i + 1, j + 1);
                q.v[3] = corner(i, j + 1);
                decal_quads.push_back(q);
            }
        }
    }
    // Then the particles, far ones first.
    for (const auto& s : fx.sprites) {
        const unsigned tex = fx.renderer.texture(s.texture);
        if (!tex) continue;
        gfx::ParticleQuad q;
        q.texture = tex;
        q.blend = s.blend;
        const float uv[4][2] = {{s.uv[0], s.uv[1]}, {s.uv[2], s.uv[1]}, {s.uv[2], s.uv[3]}, {s.uv[0], s.uv[3]}};
        gfx::Vec3 mid{0, 0, 0};
        for (int k = 0; k < 4; ++k) {
            const gfx::Vec3& p = s.corners[k];
            q.v[k] = {p.x, p.y, p.z, uv[k][0], uv[k][1], s.color[0], s.color[1], s.color[2], s.color[3]};
            mid = mid + p * 0.25f;
        }
        q.depth = depth_of(mid);
        fx.quads.push_back(q);
    }
    std::stable_sort(fx.quads.begin(), fx.quads.end(), [](const auto& a, const auto& b) { return a.depth > b.depth; });
    fx.quads.insert(fx.quads.begin(), decal_quads.begin(), decal_quads.end());
    fx.renderer.draw(clip, fx.quads);
}

} // namespace genie
