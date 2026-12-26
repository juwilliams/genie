#pragma once

// Plays the game's Swarm effects (TSData/Res/Effects/effects.package): the
// neighborhood's clouds, rainbows, sailboats, birds, surf and flower beds.
// It moves particles, the meta-particles that carry other effects (boats,
// balloons, flocks) and lays decals; the caller draws what collect() gives.
// Everything is in the game's space (Z up).

#include "content/effects.h"
#include "gfx/math.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace genie {

// A textured quad: corners 0..3 go round it, with texture coordinates
// (u0, v0), (u1, v0), (u1, v1), (u0, v1).
struct FxSprite {
    std::string texture; // without "_txtr"
    uint8_t blend = 0;   // 0 blended, 1 added, 2 multiplied
    gfx::Vec3 corners[4];
    float uv[4] = {0, 0, 1, 1};
    float color[4] = {1, 1, 1, 1};
};

// A picture laid over the ground: a square `size` across, turned `rotation`
// radians about up, its texture repeated `repeat` times.
struct FxDecalDraw {
    std::string texture;
    gfx::Vec3 center;
    float size = 1, rotation = 0, repeat = 1;
    float offset[2] = {0, 0};
    float color[4] = {1, 1, 1, 1};
};

// A model an effect shows (a sailboat, a balloon): its CRES name and where.
struct FxModelDraw {
    std::string model;
    gfx::Mat4 world;
};

class EffectsPlayer {
public:
    // The ground's height at a spot; with the water's level it keeps boats
    // and swans on the water.
    using Ground = std::function<float(float x, float y)>;

    explicit EffectsPlayer(std::shared_ptr<const EffectsDirectory> fx, uint32_t seed = 1);
    ~EffectsPlayer();
    EffectsPlayer(const EffectsPlayer&) = delete;
    EffectsPlayer& operator=(const EffectsPlayer&) = delete;

    void set_ground(Ground ground) { m_ground = std::move(ground); }
    void set_water_level(float level) { m_water = level; }

    // Starts the visual effect `name` at `where` (its own space to the
    // game's). `on_water`: what it sends roaming stays on the water. Returns
    // its id, or -1 when there's no such effect.
    int start(const std::string& name, const gfx::Mat4& where, bool on_water = false);
    // Which picture of its strip a bubble has (-1: its own), and after how
    // many seconds it goes (0: not by itself).
    void show(int id, int picture, float seconds);
    // Where it is now, when what it's on has moved.
    void move(int id, const gfx::Mat4& where);
    void stop(int id);
    // Stops it making more: what it has made plays out, then it's gone (an
    // animation's "softStop": the steam over a bath thins away).
    void stop_softly(int id);
    void clear();
    size_t playing() const { return m_playing.size(); }
    // Whether the effect is still going (not stopped, softly or at all).
    bool playing_id(int id) const;

    void update(float dt);

    // What to draw now. `right` and `up`: the camera's axes in the game's
    // space, for the particles that face it.
    void collect(const gfx::Vec3& right, const gfx::Vec3& up, std::vector<FxSprite>& sprites,
        std::vector<FxDecalDraw>& decals, std::vector<FxModelDraw>& models) const;

    // Live particles and meta-particles, everything counted.
    size_t particle_count() const;

    struct Visual;

private:
    struct Playing;
    std::unique_ptr<Visual> build(const FxVisual& visual, int depth);
    void update_visual(Visual& v, const gfx::Mat4& frame, float dt, bool on_water);
    bool m_stopping = false; // the effect being moved on is stopping softly

    std::shared_ptr<const EffectsDirectory> m_fx;
    std::vector<std::unique_ptr<Playing>> m_playing;
    Ground m_ground;
    float m_water = 0;
    int m_next_id = 1;
    mutable std::mt19937 m_random;
};

} // namespace genie
