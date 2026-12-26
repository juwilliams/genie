#include "app/effects_player.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace genie {

using gfx::Mat4;
using gfx::Vec3;

namespace {

constexpr float kTau = 6.28318531f;
constexpr int kMaxDepth = 6;            // visual effects inside visual effects
constexpr size_t kMaxParticles = 400;   // live in one emitter
constexpr size_t kMaxMetas = 64;        // live in one meta-particle emitter
constexpr float kMaxPreroll = 20;       // seconds run ahead when an effect starts
constexpr float kPrerollStep = 0.25f;

float random(std::mt19937& g, float a, float b)
{
    if (b < a) std::swap(a, b);
    return a + (b - a) * std::uniform_real_distribution<float>(0, 1)(g);
}

Vec3 v3(const FxVec3& v) { return {v[0], v[1], v[2]}; }

// A spot in a box, or in the ellipsoid inside it.
Vec3 in_box(std::mt19937& g, const FxBox& b, bool ellipsoid)
{
    Vec3 u{random(g, -1, 1), random(g, -1, 1), random(g, -1, 1)};
    if (ellipsoid) {
        for (int i = 0; i < 8 && gfx::dot(u, u) > 1; ++i) u = {random(g, -1, 1), random(g, -1, 1), random(g, -1, 1)};
    }
    const Vec3 lo = v3(b.lo), hi = v3(b.hi);
    const Vec3 c = (lo + hi) * 0.5f, h = (hi - lo) * 0.5f;
    return {c.x + h.x * u.x, c.y + h.y * u.y, c.z + h.z * u.z};
}

// Where an emitter starts a particle: in its volume, or on a ring round it.
Vec3 spawn_spot(std::mt19937& g, const FxEmitter& e)
{
    if (e.torus_width > 0) {
        const Vec3 lo = v3(e.volume.lo), hi = v3(e.volume.hi);
        const Vec3 c = (lo + hi) * 0.5f, h = (hi - lo) * 0.5f;
        const float a = random(g, 0, kTau);
        const float r = random(g, std::max(0.0f, 1 - e.torus_width), 1);
        return {c.x + h.x * r * std::cos(a), c.y + h.y * r * std::sin(a), c.z + h.z * random(g, -1, 1)};
    }
    return in_box(g, e.volume, e.ellipsoid());
}

Vec3 direction_of(const Mat4& m, const Vec3& d)
{
    return {m.m[0] * d.x + m.m[4] * d.y + m.m[8] * d.z, m.m[1] * d.x + m.m[5] * d.y + m.m[9] * d.z,
        m.m[2] * d.x + m.m[6] * d.y + m.m[10] * d.z};
}

float length(const Vec3& v) { return std::sqrt(gfx::dot(v, v)); }

// A part's place in its effect: scaled, turned and moved. Each row of its
// turn is where one of the part's own axes points (a stove's smoke, sent up
// its own z, comes out of the front; a helicopter's dust is thrown up).
Mat4 part_matrix(const FxPart& p)
{
    Mat4 m;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) m.m[c * 4 + r] = p.rotation[static_cast<size_t>(c * 3 + r)] * p.scale;
    }
    m.m[12] = p.offset[0];
    m.m[13] = p.offset[1];
    m.m[14] = p.offset[2];
    return m;
}

// A direction in the effect as a turned part's own axes have it.
Vec3 in_part(const Mat4& part, const Vec3& d)
{
    const Vec3 x{part.m[0], part.m[1], part.m[2]}, y{part.m[4], part.m[5], part.m[6]}, z{part.m[8], part.m[9], part.m[10]};
    const float scale = std::max(gfx::dot(z, z), 1e-6f);
    return {gfx::dot(d, x) / scale, gfx::dot(d, y) / scale, gfx::dot(d, z) / scale};
}

Mat4 scaled(float s)
{
    Mat4 m;
    m.m[0] = m.m[5] = m.m[10] = s;
    return m;
}

// The colour at `t` (0..1) of a list of colours spread over a particle's life.
Vec3 color_at(const std::vector<FxVec3>& colors, float t)
{
    if (colors.empty()) return {1, 1, 1};
    if (colors.size() == 1) return v3(colors[0]);
    const float x = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(colors.size() - 1);
    const size_t i = std::min(static_cast<size_t>(x), colors.size() - 2);
    const float f = x - static_cast<float>(i);
    return v3(colors[i]) * (1 - f) + v3(colors[i + 1]) * f;
}

float first(const FxCurve& c, float fallback = 1) { return c.values.empty() ? fallback : c.values[0]; }

bool has_trigger(const FxEmitter& e) { return e.rate_trigger[0] > 0 || e.rate_trigger[1] > 0; }

} // namespace

struct EffectsPlayer::Visual {
    struct Particle {
        Vec3 pos, vel;
        float age = 0, life = 1;
        float size_k = 1, alpha_k = 1, turn = 0;
        Vec3 tint{1, 1, 1};
        float walk = 0; // until it turns next
    };
    struct Emitter {
        const FxParticles* p = nullptr;
        Mat4 local;
        float size_scale = 1, alpha_scale = 1, emit_scale = 1;
        float clock = 0, carry = 0, trigger = 0, delay = 0;
        float hold = 0; // how long each lives instead (0: as the game has it)
        std::vector<Particle> live;
    };
    struct Meta {
        Vec3 pos, vel;
        Vec3 from, set_off; // where it started, and how fast
        float age = 0, life = 1, phase = 0;
        float walk = 0;
        std::unique_ptr<Visual> child;
    };
    struct MetaEmitter {
        const FxMetaParticles* m = nullptr;
        const FxVisual* base = nullptr;
        Mat4 local;
        float emit_scale = 1;
        float clock = 0, carry = 0, trigger = 0;
        bool started = false;
        bool once = false; // only the first: a bubble that stays as long as it is shown
        std::vector<Meta> live;
    };
    struct Decal {
        const FxDecal* d = nullptr;
        Mat4 local;
    };
    struct Model {
        const FxModel* m = nullptr;
        Mat4 local;
    };
    struct Child {
        Mat4 local;
        std::unique_ptr<Visual> visual;
    };
    // Laid out as seen: x is towards the camera (a glow a little before its
    // lamp, a stereo's sound waves coming at you), whichever way the thing it
    // is on faces.
    bool faces_camera = false;
    std::vector<Emitter> emitters;
    std::vector<MetaEmitter> metas;
    std::vector<Decal> decals;
    std::vector<Model> models;
    std::vector<Child> children;
};

struct EffectsPlayer::Playing {
    int id = 0;
    Mat4 where;
    bool on_water = false;
    bool stopping = false;
    float stopped_for = 0;
    int picture = -1;     // which of a strip a bubble shows
    float time_left = 0;  // until it stops by itself (0: it doesn't)
    std::unique_ptr<Visual> root;
};

EffectsPlayer::EffectsPlayer(std::shared_ptr<const EffectsDirectory> fx, uint32_t seed)
    : m_fx(std::move(fx)), m_random(seed)
{
}

EffectsPlayer::~EffectsPlayer() = default;

namespace {

// Turns `v` by `angle` about an axis square to it, picked at random: about up
// for one that goes along the ground (`flat`).
Vec3 turned(std::mt19937& g, const Vec3& v, float angle, bool flat)
{
    const float c = std::cos(angle), s = std::sin(angle);
    if (flat) return {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
    const float len = length(v);
    if (len < 1e-6f) return v;
    // Two directions square to v, and a random one in their plane.
    const Vec3 n = v * (1 / len);
    Vec3 a = std::fabs(n.z) < 0.9f ? Vec3{n.y, -n.x, 0} : Vec3{0, n.z, -n.y};
    a = a * (1 / length(a));
    const Vec3 b = gfx::cross(n, a);
    const float r = random(g, 0, kTau);
    return v * c + (a * std::cos(r) + b * std::sin(r)) * (len * s);
}

// What wandering, a pull and drag do to how something goes, over dt.
// `walk`: the seconds until it turns next.
void steer(const FxEmitter& e, const Vec3& pos, Vec3& vel, float& walk, float age_part, float dt, std::mt19937& g, bool flat)
{
    if (e.walk.on) {
        walk -= dt;
        if (walk <= 0) {
            walk = std::max(0.02f, random(g, e.walk.time[0], e.walk.time[1]));
            const float speed = random(g, e.walk.speed[0], e.walk.speed[1]);
            const float angle = kTau * (e.walk.turn_offset + random(g, -e.walk.turn, e.walk.turn));
            Vec3 way = vel;
            if (length(way) < 1e-4f) {
                // Not going anywhere yet: any way will do.
                const float a = random(g, 0, kTau);
                way = {std::cos(a), std::sin(a), 0};
            }
            vel = turned(g, way * (speed / length(way)), angle, flat);
        }
    }
    if (e.pull.on) {
        const Vec3 to = v3(e.pull.spot) - pos;
        const float far = length(to);
        // Steady within its range, easing off at the spot itself.
        if (e.pull.range <= 0 || far <= e.pull.range) vel = vel + to * (e.pull.strength.at(age_part) / std::max(far, 0.05f) * dt);
    }
    if (e.drag > 0) vel = vel * std::exp(-e.drag * dt);
}

// Moves a particle emitter on by dt: ages and moves its particles, and
// starts new ones as its rate says.
void run_emitter(EffectsPlayer::Visual::Emitter& e, float dt, std::mt19937& g, bool spawning = true)
{
    const FxParticles& p = *e.p;
    // What pulls on them pulls the effect's way, however the part is turned
    // (smoke blown out of an oven rises, bubbles do too).
    const Vec3 force = in_part(e.local, v3(p.force));
    for (auto& q : e.live) {
        q.age += dt;
        q.vel = q.vel + force * dt;
        steer(p, q.pos, q.vel, q.walk, q.age / q.life, dt, g, false);
        q.pos = q.pos + q.vel * dt;
    }
    std::erase_if(e.live, [](const auto& q) { return q.age >= q.life; });
    if (!spawning) return;

    if (e.delay > 0) {
        e.delay -= dt;
        return;
    }
    // Flag bit 0: the rate is how many may be alive at once. Bit 1: so many
    // are kept alive.
    const bool kept = (p.flags & 2) != 0;
    const bool counted = kept || (p.flags & 1) != 0;
    const size_t cap = counted ? static_cast<size_t>(std::max(1.0f, std::round(first(p.rate) * e.emit_scale))) : kMaxParticles;
    auto spawn = [&] {
        if (e.live.size() >= cap) return;
        EffectsPlayer::Visual::Particle q;
        q.pos = spawn_spot(g, p);
        const Vec3 dir = in_box(g, p.direction, false);
        q.vel = dir * random(g, p.speed[0], p.speed[1]);
        q.life = e.hold > 0 ? e.hold : std::max(0.05f, random(g, p.life[0], p.life[1]));
        q.size_k = std::max(0.0f, 1 + random(g, -p.size_vary, p.size_vary));
        q.alpha_k = std::max(0.0f, 1 + random(g, -p.alpha_vary, p.alpha_vary));
        q.tint = {1 + random(g, -p.color_vary[0], p.color_vary[0]), 1 + random(g, -p.color_vary[1], p.color_vary[1]),
            1 + random(g, -p.color_vary[2], p.color_vary[2])};
        q.turn = p.rotate_offset;
        if (p.walk.on) q.walk = random(g, p.walk.time[0], p.walk.time[1]);
        e.live.push_back(q);
    };
    if (has_trigger(p)) {
        // Bursts now and then.
        e.trigger -= dt;
        if (e.trigger <= 0) {
            const int n = std::max(1, static_cast<int>(std::round(first(p.rate) * e.emit_scale)));
            for (int i = 0; i < n; ++i) spawn();
            e.trigger = std::max(0.1f, random(g, p.rate_trigger[0], p.rate_trigger[1]));
        }
        return;
    }
    e.clock += dt;
    const float period = std::max(p.rate_time, 0.01f);
    if (p.rate_cycles > 0 && e.clock > period * static_cast<float>(p.rate_cycles)) return;
    if (kept) {
        while (e.live.size() < cap) spawn();
        return;
    }
    const float t = std::fmod(e.clock, period) / period;
    e.carry += std::max(0.0f, p.rate.at(t)) * e.emit_scale * dt;
    for (int guard = 0; e.carry >= 1 && guard < 200; ++guard) {
        e.carry -= 1;
        spawn();
    }
    e.carry = std::min(e.carry, 1.0f);
}

} // namespace

std::unique_ptr<EffectsPlayer::Visual> EffectsPlayer::build(const FxVisual& visual, int depth)
{
    auto v = std::make_unique<Visual>();
    if (depth > kMaxDepth) return v;
    v->faces_camera = (visual.flags & 3) != 0;
    const EffectsDirectory& fx = *m_fx;

    // Parts in a selection group: one of them is picked, by its chance.
    std::map<uint16_t, size_t> chosen;
    {
        std::map<uint16_t, float> totals;
        for (const auto& p : visual.parts) {
            if (p.selection_group) totals[p.selection_group] += std::max<float>(1, p.selection_chance);
        }
        std::map<uint16_t, float> roll;
        for (auto& [group, total] : totals) roll[group] = random(m_random, 0, total);
        for (size_t i = 0; i < visual.parts.size(); ++i) {
            const auto& p = visual.parts[i];
            if (!p.selection_group || chosen.contains(p.selection_group)) continue;
            float& r = roll[p.selection_group];
            r -= std::max<float>(1, p.selection_chance);
            if (r <= 0) chosen[p.selection_group] = i;
        }
    }

    for (size_t i = 0; i < visual.parts.size(); ++i) {
        const FxPart& p = visual.parts[i];
        if (p.selection_group && (!chosen.contains(p.selection_group) || chosen[p.selection_group] != i)) continue;
        const Mat4 local = part_matrix(p);
        const auto idx = static_cast<size_t>(std::max(0, p.index));
        switch (p.kind) {
        case FxPart::Visual:
            if (const FxVisual* child = fx.find(p.name)) v->children.push_back({local, build(*child, depth + 1)});
            break;
        case FxPart::Particles:
            if (p.index >= 0 && idx < fx.particles.size()) {
                Visual::Emitter e;
                e.p = &fx.particles[idx];
                e.local = local;
                e.emit_scale = p.emit_scale[0] > 0 ? p.emit_scale[0] : 1;
                e.size_scale = p.size_scale[0] > 0 ? p.size_scale[0] : 1;
                e.alpha_scale = p.alpha_scale[0] > 0 ? p.alpha_scale[0] : 1;
                if (e.p->rate_delay[0] > 0) e.delay = random(m_random, e.p->rate_delay[0], e.p->rate_delay[1]);
                // Run it ahead so it's under way when first seen; bursts
                // start at once instead.
                if (!has_trigger(*e.p)) {
                    const float preroll = std::min(e.p->preroll, kMaxPreroll);
                    for (float t = 0; t < preroll; t += kPrerollStep) run_emitter(e, kPrerollStep, m_random);
                }
                v->emitters.push_back(std::move(e));
            }
            break;
        case FxPart::MetaParticles:
            if (p.index >= 0 && idx < fx.meta_particles.size()) {
                Visual::MetaEmitter e;
                e.m = &fx.meta_particles[idx];
                e.base = fx.find(e.m->base);
                e.local = local;
                e.emit_scale = p.emit_scale[0] > 0 ? p.emit_scale[0] : 1;
                if (e.base) v->metas.push_back(std::move(e));
            }
            break;
        case FxPart::Decal:
            if (p.index >= 0 && idx < fx.decals.size()) v->decals.push_back({&fx.decals[idx], local});
            break;
        case FxPart::Sequence:
            if (p.index >= 0 && idx < fx.sequences.size() && !fx.sequences[idx].steps.empty()) {
                if (const FxVisual* child = fx.find(fx.sequences[idx].steps[0].effect)) {
                    v->children.push_back({local, build(*child, depth + 1)});
                }
            }
            break;
        case FxPart::Model:
            if (p.index >= 0 && idx < fx.models.size()) v->models.push_back({&fx.models[idx], local});
            break;
        default:
            break;
        }
    }
    return v;
}

int EffectsPlayer::start(const std::string& name, const Mat4& where, bool on_water)
{
    if (!m_fx) return -1;
    const FxVisual* visual = m_fx->find(name);
    if (!visual) return -1;
    auto p = std::make_unique<Playing>();
    p->id = m_next_id++;
    p->where = where;
    p->on_water = on_water;
    p->root = build(*visual, 0);
    // Meta-particles start out in place (update_visual with no time).
    update_visual(*p->root, where, 0, on_water);
    const int id = p->id;
    m_playing.push_back(std::move(p));
    return id;
}

void EffectsPlayer::show(int id, int picture, float seconds)
{
    for (auto& p : m_playing) {
        if (p->id != id) continue;
        p->picture = picture;
        p->time_left = seconds;
        // Its parts rise once, together, and stay up until then.
        if (seconds <= 0) continue;
        for (auto& e : p->root->metas) {
            if (e.m->course.empty()) continue;
            e.once = true;
            for (auto& m : e.live) {
                m.age = 0;
                m.life = seconds;
                for (auto& part : m.child->emitters) {
                    part.hold = seconds;
                    part.carry = 1; // there at once
                    // (Those it was run ahead by were some way through their lives.)
                    for (auto& q : part.live) {
                        q.age = 0;
                        q.life = seconds;
                    }
                }
            }
        }
    }
}

void EffectsPlayer::move(int id, const Mat4& where)
{
    for (auto& p : m_playing) {
        if (p->id == id) p->where = where;
    }
}

void EffectsPlayer::stop(int id)
{
    std::erase_if(m_playing, [id](const auto& p) { return p->id == id; });
}

bool EffectsPlayer::playing_id(int id) const
{
    for (const auto& p : m_playing) {
        if (p->id == id) return !p->stopping;
    }
    return false;
}

void EffectsPlayer::stop_softly(int id)
{
    for (auto& p : m_playing) {
        if (p->id == id) p->stopping = true;
    }
}

void EffectsPlayer::clear() { m_playing.clear(); }

namespace {
// Whether anything it made is still about.
bool still_showing(const EffectsPlayer::Visual& v)
{
    for (const auto& e : v.emitters) {
        if (!e.live.empty()) return true;
    }
    for (const auto& e : v.metas) {
        if (!e.live.empty()) return true;
    }
    for (const auto& c : v.children) {
        if (still_showing(*c.visual)) return true;
    }
    return false;
}
} // namespace

void EffectsPlayer::update(float dt)
{
    dt = std::clamp(dt, 0.0f, 0.25f);
    for (auto& p : m_playing) {
        if (p->time_left > 0 && (p->time_left -= dt) <= 0) p->stopping = true;
        m_stopping = p->stopping;
        update_visual(*p->root, p->where, dt, p->on_water);
        if (p->stopping) p->stopped_for += dt;
    }
    m_stopping = false;
    // Stopped softly: gone once the last of it has faded (or after a while).
    std::erase_if(m_playing, [](const auto& p) { return p->stopping && (p->stopped_for > 30 || !still_showing(*p->root)); });
}

namespace {

// Where a meta-particle's own effect is: its spot (plus its wiggles),
// facing the way it goes when its alignment says so.
Mat4 meta_frame(const EffectsPlayer::Visual::MetaEmitter& e, const EffectsPlayer::Visual::Meta& m)
{
    Vec3 at = m.pos;
    for (const auto& w : e.m->wiggles) {
        const float s = std::sin(kTau * w[0] * m.age + m.phase);
        at = at + Vec3{w[4], w[5], w[6]} * s;
    }
    Mat4 f = Mat4::translation(at.x, at.y, at.z);
    if (e.m->alignment == 3 && (std::fabs(m.vel.x) > 1e-4f || std::fabs(m.vel.y) > 1e-4f)) {
        // Models face +y; turn that to the way it goes.
        f = f * Mat4::rotation_z(std::atan2(m.vel.y, m.vel.x) - kTau / 4);
    }
    return f;
}

} // namespace

void EffectsPlayer::update_visual(Visual& v, const Mat4& frame, float dt, bool on_water)
{
    for (auto& e : v.emitters) {
        if (dt > 0) run_emitter(e, dt, m_random, !m_stopping);
    }
    for (auto& c : v.children) update_visual(*c.visual, frame * c.local, dt, on_water);

    for (auto& e : v.metas) {
        const FxMetaParticles& mp = *e.m;
        const Mat4 to_world = frame * e.local;
        // Whether a spot (in the emitter's space) is open water, for what
        // must stay on it.
        auto wet = [&](const Vec3& p) {
            if (!on_water || !m_ground) return true;
            const Vec3 w = to_world.project(p);
            return m_ground(w.x, w.y) < m_water - 0.3f;
        };
        for (auto& m : e.live) {
            m.age += dt;
            if (!mp.course.empty()) {
                const FxVec3 at = mp.on_course({m.from.x, m.from.y, m.from.z}, {m.set_off.x, m.set_off.y, m.set_off.z}, m.age);
                m.pos = {at[0], at[1], at[2]};
                continue;
            }
            if (dt > 0) steer(mp, m.pos, m.vel, m.walk, m.age / m.life, dt, m_random, true);
            const Vec3 next = m.pos + m.vel * dt;
            if (wet(next)) {
                m.pos = next;
            } else {
                // The shore: turn round, somewhat at random.
                const float a = random(m_random, -0.8f, 0.8f);
                const Vec3 back = m.vel * -1.0f;
                m.vel = {back.x * std::cos(a) - back.y * std::sin(a), back.x * std::sin(a) + back.y * std::cos(a), back.z};
            }
        }
        std::erase_if(e.live, [](const auto& m) { return m.age >= m.life; });

        // Bit 33: the rate is how many are about at once.
        const bool counted = ((mp.flags >> 33) & 1) != 0;
        const size_t cap = counted ? static_cast<size_t>(std::max(1.0f, std::round(first(mp.rate) * e.emit_scale))) : kMaxMetas;
        auto spawn = [&](bool any_age) {
            if (e.live.size() >= cap) return;
            Visual::Meta m;
            bool ok = false;
            for (int i = 0; i < 16 && !ok; ++i) {
                m.pos = spawn_spot(m_random, mp);
                ok = wet(m.pos);
            }
            if (!ok) return;
            m.vel = in_box(m_random, mp.direction, false) * random(m_random, mp.speed[0], mp.speed[1]);
            m.from = m.pos;
            m.set_off = m.vel;
            m.life = std::max(0.5f, random(m_random, mp.life[0], mp.life[1]));
            // When it starts, those already about are some way through their lives.
            if (any_age) m.age = random(m_random, 0, m.life * 0.8f);
            m.phase = random(m_random, 0, kTau);
            m.child = build(*e.base, 1);
            e.live.push_back(std::move(m));
        };
        if (m_stopping || e.once) {
            // Stopping: no more of them.
        } else if (!e.started) {
            e.started = true;
            if (counted && !has_trigger(mp)) {
                for (size_t i = 0; i < cap; ++i) spawn(true);
            } else {
                spawn(true);
            }
            if (has_trigger(mp)) e.trigger = random(m_random, mp.rate_trigger[0], mp.rate_trigger[1]);
        } else if (dt > 0) {
            if (has_trigger(mp)) {
                e.trigger -= dt;
                if (e.trigger <= 0) {
                    spawn(false);
                    e.trigger = std::max(0.5f, random(m_random, mp.rate_trigger[0], mp.rate_trigger[1]));
                }
            } else if (counted) {
                spawn(false);
            } else {
                e.carry += std::max(0.0f, mp.rate.at(0)) * e.emit_scale * dt;
                for (int guard = 0; e.carry >= 1 && guard < 20; ++guard) {
                    e.carry -= 1;
                    spawn(false);
                }
                e.carry = std::min(e.carry, 1.0f);
            }
        }
        for (auto& m : e.live) update_visual(*m.child, to_world * meta_frame(e, m), dt, on_water);
    }
}

namespace {

struct Collector {
    Vec3 right, up;
    std::vector<FxSprite>& sprites;
    std::vector<FxDecalDraw>& decals;
    std::vector<FxModelDraw>& models;
    int picture = -1; // the one a script picked for a bubble

    void visual(const EffectsPlayer::Visual& v, const Mat4& placed) const
    {
        const Mat4 frame = v.faces_camera ? facing_camera(placed) : placed;
        for (const auto& e : v.emitters) emitter(e, frame * e.local);
        for (const auto& c : v.children) visual(*c.visual, frame * c.local);
        for (const auto& e : v.metas) {
            const Mat4 to_world = frame * e.local;
            for (const auto& m : e.live) visual(*m.child, to_world * meta_frame(e, m));
        }
        for (const auto& d : v.decals) decal(d, frame * d.local);
        for (const auto& m : v.models) {
            if (m.m->model.empty()) continue;
            std::string name = m.m->model;
            if (!name.ends_with("_cres")) name += "_cres";
            models.push_back({std::move(name), frame * m.local * scaled(m.m->size > 0 ? m.m->size : 1)});
        }
    }

    // The place and size of `m`, turned to the camera: x towards it, y to its
    // right and z up the screen.
    Mat4 facing_camera(const Mat4& m) const
    {
        const float scale = length(direction_of(m, {0, 0, 1}));
        const Vec3 axes[3] = {gfx::cross(right, up) * scale, right * scale, up * scale};
        Mat4 out = m;
        for (int k = 0; k < 3; ++k) {
            out.m[k * 4] = axes[k].x;
            out.m[k * 4 + 1] = axes[k].y;
            out.m[k * 4 + 2] = axes[k].z;
        }
        return out;
    }

    void emitter(const EffectsPlayer::Visual::Emitter& e, const Mat4& m) const
    {
        const FxParticles& p = *e.p;
        if (p.texture.empty()) return;
        // The effect's own scale, for the particles' size.
        const float scale = length(direction_of(m, {0, 0, 1}));
        const uint8_t blend = p.draw <= 3 ? 0 : p.draw <= 6 ? 1 : 2;
        const int tu = std::max<int>(1, p.tiles_u), tv = std::max<int>(1, p.tiles_v);
        for (const auto& q : e.live) {
            const float t = std::clamp(q.age / q.life, 0.0f, 1.0f);
            const float alpha = std::clamp(p.alpha.at(t) * q.alpha_k * e.alpha_scale, 0.0f, 1.0f);
            if (alpha <= 0.003f) continue;
            const float h = std::max(0.0f, p.size.at(t)) * q.size_k * e.size_scale * scale;
            const float w = h * std::max(0.01f, p.aspect.values.empty() ? 1.0f : p.aspect.at(t));
            if (h <= 0) continue;
            FxSprite s;
            s.texture = p.texture;
            s.blend = blend;
            const Vec3 c = color_at(p.colors, t);
            s.color[0] = std::clamp(c.x * q.tint.x, 0.0f, 1.0f);
            s.color[1] = std::clamp(c.y * q.tint.y, 0.0f, 1.0f);
            s.color[2] = std::clamp(c.z * q.tint.z, 0.0f, 1.0f);
            s.color[3] = alpha;
            // Its picture: one tile of the texture, stepping through the
            // frames as it lives.
            int frame = p.frame_start;
            // (Bit 24: one a script picks.)
            if (picture >= 0 && ((p.flags >> 24) & 1) && picture < tu * tv) frame = picture;
            if (p.frame_count > 1) frame += static_cast<int>(q.age * std::max(0.0f, p.frame_speed)) % p.frame_count;
            const int col = frame % tu, row = (frame / tu) % tv;
            s.uv[0] = static_cast<float>(col) / tu;
            s.uv[1] = static_cast<float>(row) / tv;
            s.uv[2] = static_cast<float>(col + 1) / tu;
            s.uv[3] = static_cast<float>(row + 1) / tv;
            const Vec3 at = m.project(q.pos);
            Vec3 across, along;
            if (p.alignment == 1) {
                // Lying flat, its length along the way it goes (waves, birds).
                Vec3 fwd{q.vel.x, q.vel.y, 0};
                if (length(fwd) < 1e-4f) fwd = {0, 1, 0};
                fwd = gfx::normalize(direction_of(m, gfx::normalize(fwd)));
                fwd.z = 0;
                if (length(fwd) < 1e-4f) fwd = {0, 1, 0};
                fwd = gfx::normalize(fwd);
                across = Vec3{fwd.y, -fwd.x, 0} * (w * 0.5f);
                along = fwd * (h * 0.5f);
            } else {
                // Facing the camera, turned as its rotation says.
                const float a = kTau * (q.turn + (p.rotate.values.empty() ? 0.0f : p.rotate.at(t)));
                const float ca = std::cos(a), sa = std::sin(a);
                across = (right * ca + up * sa) * (w * 0.5f);
                along = (up * ca - right * sa) * (h * 0.5f);
            }
            s.corners[0] = at - across + along;
            s.corners[1] = at + across + along;
            s.corners[2] = at + across - along;
            s.corners[3] = at - across - along;
            sprites.push_back(std::move(s));
        }
    }

    void decal(const EffectsPlayer::Visual::Decal& d, const Mat4& m) const
    {
        if (d.d->texture.empty()) return;
        FxDecalDraw out;
        out.texture = d.d->texture;
        out.center = m.project({0, 0, 0});
        const Vec3 x = direction_of(m, {1, 0, 0});
        out.size = std::max(0.0f, first(d.d->size)) * length(x);
        out.rotation = std::atan2(x.y, x.x) + kTau * first(d.d->rotate, 0);
        out.repeat = d.d->texture_repeat > 0 ? d.d->texture_repeat : 1;
        out.offset[0] = d.d->texture_offset[0];
        out.offset[1] = d.d->texture_offset[1];
        const Vec3 c = color_at(d.d->colors, 0);
        out.color[0] = c.x;
        out.color[1] = c.y;
        out.color[2] = c.z;
        float alpha = 0;
        for (float a : d.d->alpha.values) alpha = std::max(alpha, a);
        out.color[3] = d.d->alpha.values.empty() ? 1.0f : std::clamp(alpha, 0.0f, 1.0f);
        if (out.size > 0 && out.color[3] > 0) decals.push_back(std::move(out));
    }
};

size_t count(const EffectsPlayer::Visual& v)
{
    size_t n = 0;
    for (const auto& e : v.emitters) n += e.live.size();
    for (const auto& c : v.children) n += count(*c.visual);
    for (const auto& e : v.metas) {
        n += e.live.size();
        for (const auto& m : e.live) n += count(*m.child);
    }
    return n;
}

} // namespace

void EffectsPlayer::collect(const Vec3& right, const Vec3& up, std::vector<FxSprite>& sprites,
    std::vector<FxDecalDraw>& decals, std::vector<FxModelDraw>& models) const
{
    for (const auto& p : m_playing) Collector{right, up, sprites, decals, models, p->picture}.visual(*p->root, p->where);
}

size_t EffectsPlayer::particle_count() const
{
    size_t n = 0;
    for (const auto& p : m_playing) n += count(*p->root);
    return n;
}

} // namespace genie
