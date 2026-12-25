#pragma once

// The game's effects directory (TSData/Res/Effects/effects.package, type
// 0xEA5118B0): Maxis' "Swarm" effects, compiled from the artists' text
// scripts. Named visual effects are lists of parts, each a particle system,
// a meta-particle system (particles that are themselves effects: a flock of
// birds), a decal laid on the ground, a model, a sequence of effects, or
// another visual effect, placed by a transform within the whole.
//
// The binary layout follows the notes and reader of the OpenTS2 project
// (github.com/LazyDuchess/OpenTS2, Files/Formats/DBPF/EffectsCodec.cs);
// fields whose meaning isn't known are read past.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t EffectsDirectory = 0xEA5118B0;
} // namespace type_ids

using FxVec2 = std::array<float, 2>;
using FxVec3 = std::array<float, 3>;

// A value over a particle's life, as evenly spaced samples (one: constant).
struct FxCurve {
    std::vector<float> values;
    float at(float t) const; // t in 0..1, linearly between samples
};

struct FxBox {
    FxVec3 lo{}, hi{};
};

// How a particle wanders: every now and then it turns, and goes on at a new speed.
struct FxWalk {
    bool on = false;
    FxVec2 time{5, 5};     // seconds between turns
    FxVec2 speed{};
    float turn = 0.25f;    // how far a turn goes either way, in whole turns
    float turn_offset = 0; // what every turn adds
};

// A spot that pulls particles to it, which keeps flies about their food.
struct FxPull {
    bool on = false;
    FxVec3 spot{};
    float range = 1;  // how far out it pulls (0: from anywhere)
    FxCurve strength; // over a particle's life; less than nothing pushes
};

// What particles and meta-particles share.
struct FxEmitter {
    uint64_t flags = 0;
    FxVec2 life{1, 1}; // seconds, a random life between
    float preroll = 0;  // seconds run before it's first seen
    FxVec2 rate_delay{}, rate_trigger{};
    FxBox direction;    // the range directions are picked from
    FxVec2 speed{};
    FxBox volume;       // where particles start
    float torus_width = -1;
    FxCurve rate;       // particles a second, over rate_time seconds
    float rate_time = 0;
    uint32_t rate_cycles = 0; // 0: forever
    FxCurve size;
    float size_vary = 0;
    FxCurve aspect;
    float aspect_vary = 0;
    std::vector<FxVec3> colors; // over a particle's life
    FxVec3 color_vary{};
    FxCurve alpha;
    float alpha_vary = 0;
    uint8_t alignment = 0;
    std::vector<std::array<float, 7>> wiggles; // time rate, rate direction, wiggle direction
    float drag = 0; // the share of its speed it loses, per second
    FxWalk walk;
    FxPull pull;

    bool ellipsoid() const { return (flags >> 8) & 1; }
};

struct FxParticles : FxEmitter {
    float rotate_offset = 0;
    FxCurve rotate;            // turns of the picture over its life
    std::string texture;       // without "_txtr"
    uint8_t tiles_u = 1, tiles_v = 1;
    uint8_t draw = 0;          // 0-3: blended, 4-6: added, 7: multiplied
    float layer = 0, frame_speed = 0;
    uint8_t frame_start = 0, frame_count = 0;
    FxVec3 force{};            // gravity and wind (read but not known for sure)
};

struct FxMetaParticles : FxEmitter {
    std::string base; // the visual effect each particle is
    // A course each keeps to instead of flying on, in the emitter's space: where
    // it is and how fast it goes at which age, from where and as it set off
    // (the lights running about a pinball machine's table).
    struct Waypoint {
        FxVec3 at{}, velocity{};
        float time = 0; // seconds
    };
    std::vector<Waypoint> course;
    // Where it is at `age` on the course, having set off from `from` at `velocity`.
    FxVec3 on_course(const FxVec3& from, const FxVec3& velocity, float age) const;
};

struct FxDecal {
    std::string texture;
    uint8_t life_type = 0;
    float life = 0;
    FxCurve rotate, size, alpha, aspect;
    std::vector<FxVec3> colors;
    float texture_repeat = 1;
    FxVec2 texture_offset{};
};

struct FxModel {
    std::string model; // CRES name
    float size = 1;
    FxVec3 color{1, 1, 1};
    float alpha = 1;
};

struct FxSequence {
    struct Step {
        FxVec2 time{}; // seconds it plays, between
        std::string effect;
    };
    std::vector<Step> steps;
    uint32_t flags = 0;
};

// One part of a visual effect.
struct FxPart {
    enum Kind : uint8_t { Visual = 0, Particles = 1, MetaParticles = 2, Decal = 3, Sequence = 6, Model = 10 };
    std::string name;
    uint8_t kind = 0;
    uint32_t flags = 0;
    // Where it sits in the effect: scaled, turned, moved.
    float scale = 1;
    std::array<float, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1}; // row by row: where the part's own x, y and z point
    FxVec3 offset{};
    FxVec2 emit_scale{1, 1}, size_scale{1, 1}, alpha_scale{1, 1};
    uint16_t selection_group = 0, selection_chance = 0;
    float time_scale = 1;
    int32_t index = -1; // into the directory's list of its kind
};

struct FxVisual {
    uint32_t flags = 0;
    std::vector<FxPart> parts;
};

struct EffectsDirectory {
    std::vector<FxParticles> particles;
    std::vector<FxMetaParticles> meta_particles;
    std::vector<FxDecal> decals;
    std::vector<FxSequence> sequences;
    std::vector<FxModel> models;
    std::vector<FxVisual> visuals;
    std::unordered_map<std::string, uint32_t> names; // visual effects by name

    const FxVisual* find(const std::string& name) const;
    static std::optional<EffectsDirectory> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
