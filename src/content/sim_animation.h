#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t Animation = 0xFB00791E; // ANIM: a scenegraph collection with one cAnimResourceConst block
} // namespace type_ids

// One animated value of a skeleton node: a rotation, a position or a single
// number, each component keyed over time (in ticks).
struct AnimationChannel {
    enum Attribute : int { Rotation = 0, Position = 1 };
    enum Kind : int { Scalar = 0, EulerDegrees = 3, Vector = 4 };

    struct Key {
        float tick = 0;
        float value = 0;
    };

    std::string name; // the skeleton node it drives
    int attribute = -1;
    int kind = -1;
    std::vector<std::vector<Key>> components;

    // A component's value at `tick`, linear between keys and held past the ends.
    float sample(size_t component, float tick) const;
};

// A moment an animation marks: a sound to play, an object to grab, ...
// `text` holds its settings, one "key=value" a line ("sound_name=door_open").
struct AnimationEvent {
    float tick = 0;
    int type = 0; // 1014 for sounds
    std::string text;

    // The value of a setting, empty when it isn't there.
    std::string value(std::string_view key) const;
    // The sound it plays, empty for other events.
    std::string sound() const { return value("sound_name"); }
};

// Finds an animation's events: fourteen-byte records (time, type, text
// length, between two copies of a marker), then their texts in order.
std::vector<AnimationEvent> parse_animation_events(std::span<const uint8_t> data);

// A skeletal animation (cAnimResourceConst). IK chains are not read.
struct Animation {
    // Ticks are 1/800 of a second.
    static constexpr float kSecondsPerTick = 0.03f / 24.0f;

    std::string name;
    int duration_ticks = 0;
    std::vector<AnimationChannel> channels;
    std::vector<AnimationEvent> events;

    float seconds() const { return static_cast<float>(duration_ticks) * kSecondsPerTick; }
    // The channel for a node and attribute, with at least `components` components.
    const AnimationChannel* find(std::string_view node, int attribute, size_t components = 3) const;

    // How fast an in-place walk carries a Sim forward (+Y), in units per
    // second: how fast a planted foot slides back. 0 when it has no feet.
    float walk_speed() const;

    static std::optional<Animation> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
