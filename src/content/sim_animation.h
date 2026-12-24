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
    enum Attribute : int { Rotation = 0, Position = 1, Weight = 2 }; // Weight: a morph's (blend shape's), one component
    enum Kind : int { Scalar = 0, EulerDegrees = 3, Vector = 4 };

    struct Key {
        float tick = 0;
        float value = 0;
    };

    std::string name; // the skeleton node it drives
    int target = 0;   // which of the animation's skeletons (Animation::targets) it drives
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
    int type = 0; // 1014 for sounds, 1005 for scripts' events, 8 for effects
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
    // From the animation's header: its flags (1: moves the whole body),
    // its priority when played over another, its kind of locomotion, and
    // how far it carries and turns the Sim by its end (radians, units),
    // which the game adds to where the Sim is once it has played.
    int flags = 0;
    int priority = 0;
    int locomotion_type = 0;
    float heading_offset = 0;
    float locomotion_distance = 0;
    float velocity = 0;
    float turn_rotation = 0;
    // The skeletons it moves, by name: an a2o animation moves the Sim's
    // ("auskel") and the object's, each with channels of its own, and both
    // can name a node the same ("root_rot").
    std::vector<std::string> targets;
    std::vector<AnimationChannel> channels;
    std::vector<AnimationEvent> events;
    // Hand targets keyed from a joint of the body rather than in the
    // animation's own space (a jog's pumping hand from the belly, a hand
    // on the hip from the hip): the target's name and the joint's name
    // hash (CRC-32/MPEG-2 of the name), from the animation's IK chains.
    std::vector<std::pair<std::string, uint32_t>> target_frames;
    // The joint hash a target is keyed from, 0 for the animation's own space.
    uint32_t target_frame(std::string_view target) const;
    // Its IK chains, as the game reads them (names by hash: CRC-32/MPEG-2):
    // a limb from `begin` to `end` bone that reaches for targets, each a
    // node the animation keys (`translation`, `rotation`) in the frame of
    // `bone` (0: the animation's own space; else a joint of the Sim, or a
    // node of the object the script names as the animation's IK object),
    // with `weight` the channel saying how much the chain follows them.
    struct IkTarget {
        int type = 0;
        uint32_t bone = 0, bone_mirror = 0, rotation = 0, rotation2 = 0, translation = 0, contact = 0;
    };
    struct IkChain {
        int target = 0; // whose (Animation::targets)
        uint32_t name = 0, name_mirror = 0, strategy = 0;
        uint32_t begin = 0, begin_mirror = 0, end = 0, end_mirror = 0;
        uint32_t twist = 0, twist_bone = 0, twist_bone_mirror = 0, weight = 0;
        std::vector<IkTarget> targets;
    };
    std::vector<IkChain> ik_chains;

    // Whether all it does is weigh blend shapes, moving no node.
    bool only_shapes() const;
    float seconds() const { return static_cast<float>(duration_ticks) * kSecondsPerTick; }
    // Whose channels: any skeleton's, the Sim's (its body, face and blends)
    // or the object's in an a2o or o2a animation.
    enum class Skeletons { Any, Sim, Object };
    // Whether a target is a Sim's body: an adult's ("auskel"; teens and
    // elders have it too), a child's, a toddler's or a baby's. (Taken for an
    // object's, a child's own animations left it standing beside the taxi it
    // was getting out of.)
    static bool sim_body(std::string_view target);
    // Whether a target is the Sim's: its body, its face and teeth
    // blends and the shared "*" settings.
    bool sim_target(int target) const;
    // The target for a skeleton by its name (its root node's: "fridge",
    // "trashbag"), -1 if the animation doesn't move it. The game moves only
    // the skeleton a target names: an animation for the bag a Sim puts in
    // a trash can doesn't turn the can.
    int target_named(std::string_view skeleton) const;
    // The channel for a node and attribute, with at least `components` components.
    // With `target` 0 or more, only that target's channels.
    const AnimationChannel* find(std::string_view node, int attribute, size_t components = 3, Skeletons which = Skeletons::Any,
        int target = -1) const;

    // How fast an in-place walk carries a Sim forward (+Y), in units per
    // second: how fast a planted foot slides back. 0 when it has no feet.
    float walk_speed() const;

    static std::optional<Animation> parse(std::span<const uint8_t> data, std::string& error);

    // Whether it moves a Sim's whole body (its root): an eating loop moves
    // only the arms and head, and is played over the pose the Sim is in.
    bool moves_sim_root() const;
    // This animation over another held at `base_tick`: what this one doesn't
    // move of the Sim stays as the other left it (a seated Sim stays seated
    // while it eats).
    Animation over(const Animation& base, float base_tick) const;
    // This animation with `overlay`'s channels for the Sim's body added (a
    // carry pose's arm on a walk): in place of this one's own where
    // `replace`, else only where this one leaves them be.
    Animation with(const Animation& overlay, bool replace) const;
    // This animation stopped at `tick`: every channel keyed once, as it is then.
    Animation held_at(float tick) const;
    // This animation under `over`, an object's overlay: wherever `over`
    // keys a node (any skeleton's), its keys take the place of this one's
    // (the espresso cup's pose in the hand over the animation that empties
    // it, which otherwise sets the cup back to where it sits in the machine).
    Animation topped_by(const Animation& over) const;
};

} // namespace genie
