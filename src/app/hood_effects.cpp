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
#include <charconv>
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
    // On a lot: which lot, and what plays by its key.
    int lot = -1;
    std::unordered_map<std::string, int> keyed;
};

int NeighborhoodView::decoration_ghost_model(const std::string& cres_name)
{
    // (Its marker's meshes, which its placed copies leave out.)
    return model_id(cres_name);
}

// The game's effects (read once, shared by the neighborhood's player and the lot's).
std::shared_ptr<const EffectsDirectory> NeighborhoodView::effects_directory()
{
    if (m_fx_tried) return m_fx_directory;
    m_fx_tried = true;
    std::string error;
    const ResourceKey key{type_ids::EffectsDirectory, kEffectsGroup, 1, 0};
    auto data = m_resources.read(key, error);
    auto dir = data ? EffectsDirectory::parse(*data, error) : std::nullopt;
    if (!dir) {
        log::warn("Effects unavailable: {}", error);
        return nullptr;
    }
    log::info("Effects: {} visual effects, {} particle systems", dir->visuals.size(), dir->particles.size());
    m_fx_directory = std::make_shared<const EffectsDirectory>(std::move(*dir));
    return m_fx_directory;
}

void NeighborhoodView::update_hood_effects(double dt)
{
    if (!m_hood_fx) m_hood_fx = std::make_shared<HoodEffects>();
    HoodEffects& fx = *m_hood_fx;
    if (!fx.tried) {
        fx.tried = true;
        auto dir = effects_directory();
        if (!dir) return;
        fx.player = std::make_unique<EffectsPlayer>(std::move(dir), 0x5EED);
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
    draw_effects(*m_hood_fx, vp, particles, true);
}

void NeighborhoodView::draw_effects(HoodEffects& fx, const gfx::Mat4& vp, bool particles, bool on_ground)
{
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
            // (On a lot, laid on the floor where it is.)
            const float z = on_ground ? std::max(ground_height(m_site_map, x, y), d.center.z - 1.0f) + 0.25f : d.center.z + 0.02f;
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

// The open lot's effects: what its objects' and Sims' animations start (a
// bath's steam, a shower's spray) and scripts' Effect steps. Each plays
// under a key (what it's on and its name), so the step or animation event
// that stops it finds it.
HoodEffects* NeighborhoodView::lot_effects()
{
    if (m_selected < 0) return nullptr;
    if (!m_lot_fx) m_lot_fx = std::make_shared<HoodEffects>();
    HoodEffects& fx = *m_lot_fx;
    if (!fx.tried) {
        fx.tried = true;
        auto dir = effects_directory();
        if (!dir) return nullptr;
        fx.player = std::make_unique<EffectsPlayer>(std::move(dir), 0x10F7);
        fx.player->set_ground([this](float x, float y) { return ground_height(m_site_map, x, y); });
    }
    if (!fx.player) return nullptr;
    // Another lot: what played on the last one is gone.
    const int lot = m_lots[static_cast<size_t>(m_selected)].id;
    if (fx.lot != lot) {
        fx.player->clear();
        fx.keyed.clear();
        fx.lot = lot;
    }
    return &fx;
}

void NeighborhoodView::start_lot_effect(const std::string& key, const std::string& name, const gfx::Mat4& view_world, const SimAntics::EffectShow& show)
{
    HoodEffects* fx = lot_effects();
    if (!fx) return;
    if (auto it = fx->keyed.find(key); it != fx->keyed.end()) {
        if (fx->player->playing_id(it->second)) return; // already going
        fx->keyed.erase(it);
    }
    const gfx::Mat4 game = gfx::Mat4::game_to_view().inverse() * view_world;
    const int id = fx->player->start(name, game);
    if (id >= 0 && (show.picture >= 0 || show.ticks > 0)) fx->player->show(id, show.picture, static_cast<float>(show.ticks) / 30.0f);
    if (id < 0) {
        log::debug("Effect {} unknown", name);
        return;
    }
    log::debug("Effect {} starts ({})", name, key);
    fx->keyed[key] = id;
}

void NeighborhoodView::stop_lot_effect(const std::string& key, bool softly)
{
    if (!m_lot_fx || !m_lot_fx->player) return;
    HoodEffects& fx = *m_lot_fx;
    auto stop = [&](int id) { softly ? fx.player->stop_softly(id) : fx.player->stop(id); };
    if (!key.empty() && key.back() == '*') {
        // Everything on one thing ("<instance>:*").
        const std::string prefix = key.substr(0, key.size() - 1);
        for (auto it = fx.keyed.begin(); it != fx.keyed.end();) {
            if (it->first.starts_with(prefix)) {
                stop(it->second);
                it = fx.keyed.erase(it);
            } else {
                ++it;
            }
        }
        return;
    }
    if (auto it = fx.keyed.find(key); it != fx.keyed.end()) {
        stop(it->second);
        log::debug("Effect stops ({})", key);
        fx.keyed.erase(it);
    }
}

std::vector<std::string> NeighborhoodView::effects_on_nothing() const
{
    std::vector<std::string> out;
    if (!m_lot_fx || !m_lot_fx->player || m_selected < 0) return out;
    // What's there to be played on: Sims on the lot, and objects still on it.
    std::set<size_t> there;
    for (const Walker& w : m_walkers) {
        if (!w.away) there.insert(w.instance);
    }
    const auto pickables = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (pickables != m_lot_pickables.end()) {
        for (const Pickable& p : pickables->second) {
            if (p.object_id && m_vm_objects.contains(static_cast<int16_t>(p.object_id))) there.insert(m_lot_contents_start + p.offset);
        }
    }
    for (const auto& [key, id] : m_lot_fx->keyed) {
        size_t instance = 0;
        const size_t colon = key.find(':');
        if (colon == std::string::npos || std::from_chars(key.data(), key.data() + colon, instance).ptr != key.data() + colon) continue;
        if (m_lot_fx->player->playing_id(id) && !there.contains(instance)) out.push_back(key.substr(colon + 1));
    }
    return out;
}

void NeighborhoodView::rename_lot_effects(const std::function<std::string(const std::string&)>& rename)
{
    if (!m_lot_fx) return;
    auto was = std::move(m_lot_fx->keyed);
    m_lot_fx->keyed.clear();
    for (auto& [key, id] : was) m_lot_fx->keyed.emplace(rename(key), id);
}

void NeighborhoodView::update_lot_effects(double dt)
{
    if (m_selected < 0 || !m_lot_fx || !m_lot_fx->player) return;
    // They go where what they're on goes: the flies on spoiled food come
    // along to the sink.
    for (const auto& [key, bone] : m_effect_bones) {
        const auto playing = m_lot_fx->keyed.find(key);
        const size_t colon = key.find(':');
        size_t instance = 0;
        if (playing == m_lot_fx->keyed.end() || colon == std::string::npos) continue;
        if (std::from_chars(key.data(), key.data() + colon, instance).ptr != key.data() + colon) continue;
        const std::string effect = key.substr(colon + 1, key.find('@', colon) - colon - 1);
        m_lot_fx->player->move(playing->second, gfx::Mat4::game_to_view().inverse() * bone_world(instance, effect_place(instance, effect, bone)));
    }
    m_lot_fx->player->update(static_cast<float>(dt));
}

void NeighborhoodView::draw_lot_effects(const gfx::Mat4& vp, bool particles)
{
    if (m_selected < 0 || !m_lot_fx || !m_lot_fx->player || !m_lot_fx->player->playing()) return;
    draw_effects(*m_lot_fx, vp, particles, false);
}

} // namespace genie
