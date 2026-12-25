#include "content/effects.h"

#include "content/binary_reader.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace genie {

namespace {

FxVec2 vec2(BinaryReader& r)
{
    const float a = r.f32();
    return {a, r.f32()};
}

FxVec3 vec3(BinaryReader& r)
{
    const float a = r.f32(), b = r.f32();
    return {a, b, r.f32()};
}

bool sane(BinaryReader& r, uint32_t n, size_t each)
{
    return r.ok() && static_cast<uint64_t>(n) * each <= r.remaining();
}

FxCurve curve(BinaryReader& r)
{
    FxCurve c;
    const uint32_t n = r.u32();
    if (!sane(r, n, 4)) {
        r.skip(r.remaining() + 1);
        return c;
    }
    c.values.resize(n);
    for (float& v : c.values) v = r.f32();
    return c;
}

std::vector<FxVec3> vec3s(BinaryReader& r)
{
    std::vector<FxVec3> out;
    const uint32_t n = r.u32();
    if (!sane(r, n, 12)) {
        r.skip(r.remaining() + 1);
        return out;
    }
    out.resize(n);
    for (auto& v : out) v = vec3(r);
    return out;
}

std::string str(BinaryReader& r)
{
    const uint32_t n = r.u32();
    if (!sane(r, n, 1)) {
        r.skip(r.remaining() + 1);
        return {};
    }
    return r.fixed_string(n);
}

FxBox box(BinaryReader& r)
{
    FxBox b;
    b.lo = vec3(r);
    b.hi = vec3(r);
    return b;
}

void life_and_emission(BinaryReader& r, FxEmitter& e, uint16_t version, bool meta)
{
    e.life = vec2(r);
    e.preroll = r.f32();
    e.rate_delay = vec2(r);
    e.rate_trigger = vec2(r);
    e.direction = box(r);
    e.speed = vec2(r);
    e.volume = box(r);
    if ((meta && version > 1) || (!meta && version > 2)) e.torus_width = r.f32();
    e.rate = curve(r);
    e.rate_time = r.f32();
    e.rate_cycles = meta ? r.u32() : r.u16();
}

void size(BinaryReader& r, FxEmitter& e)
{
    e.size = curve(r);
    e.size_vary = r.f32();
    e.aspect = curve(r);
    e.aspect_vary = r.f32();
}

void wiggles(BinaryReader& r, FxEmitter& e)
{
    const uint32_t n = r.u32();
    if (!sane(r, n, 28)) {
        r.skip(r.remaining() + 1);
        return;
    }
    e.wiggles.resize(n);
    for (auto& w : e.wiggles) {
        for (float& v : w) v = r.f32();
    }
}

void walk(BinaryReader& r, FxWalk& w)
{
    w.time = vec2(r);
    w.speed = vec2(r);
    w.turn = r.f32();
    w.turn_offset = r.f32();
}

void pull(BinaryReader& r, FxPull& p)
{
    p.spot = vec3(r);
    p.strength = curve(r);
    p.range = r.f32();
}

// How many shapes its particles bump into (the shapes themselves aren't kept).
uint32_t colliders(BinaryReader& r)
{
    const uint32_t n = r.u32();
    if (!sane(r, n, 4)) {
        r.skip(r.remaining() + 1);
        return 0;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        const uint32_t flags = r.u32();
        uint8_t b = 0;
        if (flags & 1) b = r.u8();
        str(r);
        r.skip(36);
        r.skip(8);
        if ((flags & 1) && b != 0) r.skip(4);
        r.skip(8);
        str(r);
        str(r);
    }
    return n;
}

bool read_particles(BinaryReader& r, FxParticles& p, std::string& error)
{
    const uint16_t version = r.u16();
    if (version >= 5) {
        error = std::format("particle effect version {} isn't known", version);
        return false;
    }
    p.flags = r.u32();
    life_and_emission(r, p, version, false);
    r.f32(); // rate speed scale
    size(r, p);
    vec3(r); // rotate axis
    vec3(r);
    r.u8();
    r.skip(8);
    p.rotate_offset = r.f32();
    r.f32();
    p.rotate = curve(r);
    curve(r);
    p.alpha = curve(r);
    p.alpha_vary = r.f32();
    p.colors = vec3s(r);
    p.color_vary = vec3(r);
    p.texture = str(r);
    p.tiles_u = r.u8();
    p.tiles_v = r.u8();
    p.alignment = r.u8();
    p.draw = r.u8();
    p.layer = r.f32();
    p.frame_speed = r.f32();
    p.frame_start = r.u8();
    p.frame_count = r.u8();
    p.force = vec3(r);
    r.skip(8);  // wind, a pull to a spot
    vec3(r);    // that spot
    p.drag = r.f32();
    r.f32();    // stretched the way it goes
    r.f32();    // screw
    wiggles(r, p);
    r.skip(4); // bloom
    colliders(r);
    str(r);
    r.skip(32); // terrain interaction
    r.skip(8);
    walk(r, p.walk);
    p.walk.on = (p.flags >> 20) & 1;
    pull(r, p.pull);
    p.pull.on = (p.flags >> 26) & 1;
    return r.ok();
}

bool read_meta_particles(BinaryReader& r, FxMetaParticles& m, std::string& error)
{
    const uint16_t version = r.u16();
    if (version >= 3) {
        error = std::format("meta-particle effect version {} isn't known", version);
        return false;
    }
    m.flags = r.u32();
    m.flags |= static_cast<uint64_t>(r.u32()) << 32;
    life_and_emission(r, m, version, true);
    size(r, m);
    curve(r); // rotate
    r.skip(8);
    m.colors = vec3s(r);
    m.color_vary = vec3(r);
    m.alpha = curve(r);
    m.alpha_vary = r.f32();
    m.base = str(r);
    m.alignment = r.u8();
    r.skip(12 + 8 + 12);
    m.drag = r.f32();
    r.f32(); // screw
    wiggles(r, m);
    r.skip(4);
    const bool walled = colliders(r) > 0;
    r.skip(32);
    r.skip(8);
    walk(r, m.walk);
    // What shapes keep in (fish in their tank) would swim off through them.
    m.walk.on = ((m.flags >> 56) & 1) && !walled;
    r.f32();
    r.skip(8 + 8 + 12); // another way of wandering
    r.skip(12 + 12);
    pull(r, m.pull);
    m.pull.on = ((m.flags >> 59) & 1) && !walled;
    const uint32_t tractors = r.u32();
    if (!sane(r, tractors, 28)) return false;
    for (uint32_t i = 0; i < tractors; ++i) {
        FxMetaParticles::Waypoint w;
        w.at = vec3(r);
        w.velocity = vec3(r);
        w.time = r.f32();
        if ((m.flags >> 61) & 1) m.course.push_back(w);
    }
    r.f32();
    return r.ok();
}

bool read_decal(BinaryReader& r, FxDecal& d)
{
    r.u16();
    r.u32();
    d.texture = str(r);
    r.u8();
    d.life_type = r.u8();
    d.life = r.f32();
    d.rotate = curve(r);
    d.size = curve(r);
    d.alpha = curve(r);
    d.colors = vec3s(r);
    d.aspect = curve(r);
    r.skip(12);
    d.texture_repeat = r.f32();
    d.texture_offset = vec2(r);
    return r.ok();
}

} // namespace

float FxCurve::at(float t) const
{
    if (values.empty()) return 1;
    if (values.size() == 1) return values[0];
    const float x = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(values.size() - 1);
    const size_t i = std::min(static_cast<size_t>(x), values.size() - 2);
    const float f = x - static_cast<float>(i);
    return values[i] * (1 - f) + values[i + 1] * f;
}

FxVec3 FxMetaParticles::on_course(const FxVec3& from, const FxVec3& velocity, float age) const
{
    Waypoint last{from, velocity, 0};
    for (const Waypoint& next : course) {
        const float span = next.time - last.time;
        if (span < 0) break;
        if (age < next.time && span > 0) {
            // A smooth curve through both, at the speeds they give.
            const float t = std::max(0.0f, age - last.time) / span, t2 = t * t, t3 = t2 * t;
            FxVec3 out;
            for (size_t i = 0; i < 3; ++i) {
                out[i] = (2 * t3 - 3 * t2 + 1) * last.at[i] + (t3 - 2 * t2 + t) * span * last.velocity[i] + (3 * t2 - 2 * t3) * next.at[i] +
                    (t3 - t2) * span * next.velocity[i];
            }
            return out;
        }
        last = next;
    }
    return last.at;
}

const FxVisual* EffectsDirectory::find(const std::string& name) const
{
    std::string key = name;
    std::ranges::transform(key, key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto it = names.find(key);
    if (it == names.end() || it->second >= visuals.size()) return nullptr;
    return &visuals[it->second];
}

std::optional<EffectsDirectory> EffectsDirectory::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    EffectsDirectory fx;
    r.u16();
    auto count = [&](size_t each) -> uint32_t {
        const uint32_t n = r.u32();
        return sane(r, n, each) ? n : 0;
    };
    auto fail = [&](const char* what) {
        if (error.empty()) error = std::format("effects directory: {} unreadable at byte {}", what, r.pos());
        return std::nullopt;
    };
    fx.particles.resize(count(64));
    for (auto& p : fx.particles) {
        if (!read_particles(r, p, error)) return fail("particle effects");
    }
    fx.meta_particles.resize(count(64));
    for (auto& m : fx.meta_particles) {
        if (!read_meta_particles(r, m, error)) return fail("meta-particle effects");
    }
    fx.decals.resize(count(16));
    for (auto& d : fx.decals) {
        if (!read_decal(r, d)) return fail("decals");
    }
    if (r.u32() != 0 || r.u32() != 0) return fail("brushes");
    fx.sequences.resize(count(10));
    for (auto& s : fx.sequences) {
        r.u16();
        const uint32_t n = count(12);
        s.steps.resize(n);
        for (auto& step : s.steps) {
            step.time = vec2(r);
            step.effect = str(r);
        }
        s.flags = r.u32();
    }
    const uint32_t sounds = count(22);
    for (uint32_t i = 0; i < sounds; ++i) r.skip(2 + 4 + 4 + 12);
    const uint32_t cameras = count(16);
    for (uint32_t i = 0; i < cameras && r.ok(); ++i) {
        r.skip(2 + 4 + 4 + 4);
        curve(r);
        curve(r);
        r.skip(4 + 1);
        for (int k = 0; k < 7; ++k) curve(r);
        r.skip(2 + 4);
        str(r);
    }
    if (r.u32() != 0) return fail("game effects");
    fx.models.resize(count(10));
    for (auto& m : fx.models) {
        r.u16();
        m.model = str(r);
        m.size = r.f32();
        m.color = vec3(r);
        m.alpha = r.f32();
    }
    const uint32_t screens = count(10);
    for (uint32_t i = 0; i < screens && r.ok(); ++i) {
        r.skip(2 + 1 + 4);
        vec3s(r);
        curve(r);
        r.skip(8);
        str(r);
    }
    const uint32_t waters = count(10);
    for (uint32_t i = 0; i < waters && r.ok(); ++i) {
        r.u16();
        const uint32_t flags = r.u32();
        r.skip(flags == 0 ? 8 : 1 + 1 + 2 + 16);
        r.skip(4);
    }
    if (r.u32() != 0) return fail("light effects");
    if (!r.ok()) return fail("effects");
    const uint16_t version = r.u16();
    fx.visuals.resize(count(20));
    for (auto& v : fx.visuals) {
        v.flags = r.u32();
        r.u16();
        if (version < 3) r.u16();
        else r.u32();
        r.skip(8 + 8);
        const uint32_t n = count(20);
        v.parts.resize(n);
        for (auto& p : v.parts) {
            p.name = str(r);
            p.kind = r.u8();
            p.flags = r.u32();
            r.u8();
            p.scale = r.f32();
            for (float& m : p.rotation) m = r.f32();
            p.offset = vec3(r);
            r.skip(2); // levels of detail
            p.emit_scale = vec2(r);
            p.size_scale = vec2(r);
            p.alpha_scale = vec2(r);
            if (version < 3) r.skip(4);
            p.selection_group = r.u16();
            p.selection_chance = r.u16();
            p.time_scale = r.f32();
            p.index = r.i32();
        }
        if (!r.ok()) return fail("visual effects");
    }
    for (int guard = 0; guard < 1000000 && r.ok(); ++guard) {
        std::string name = str(r);
        const uint32_t id = r.u32();
        if (!r.ok()) break;
        if (name == "end") return fx;
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        fx.names[std::move(name)] = id;
    }
    return fail("effect names");
}

} // namespace genie
