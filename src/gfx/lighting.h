#pragma once

#include "gfx/math.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace genie::gfx {

// A light shining from one direction: `direction` points toward the light, in
// scene space (Y up); `color` is already multiplied by the light's intensity.
struct DirectionalLight {
    Vec3 direction{0, 1, 0};
    Vec3 color{0, 0, 0};
};

// The light of one moment of the day, shared by every renderer. Directions
// are in scene space (Y up). A surface lit at angle `diffuse` (0..1) gets
// ambient + sun * diffuse; at noon that is about 0.45 + 0.65 * diffuse.
//
// With the game's own lighting states (its Lighting.txt), a surface also gets
// each of `extra` (the game's sky and fill lights), Sims get `sim_fill` too,
// light reaches only the side facing it, and, as in the game's vertex
// lighting, a surface's light times its material's diffuse color stops at 1.
struct Lighting {
    Vec3 direction{0.4f, 0.8f, 0.3f}; // toward the sun (or the moon at night)
    Vec3 sun{0.65f, 0.65f, 0.65f};    // direct light color
    Vec3 ambient{0.45f, 0.45f, 0.45f};
    Vec3 sky{0.55f, 0.70f, 0.85f};    // background color
    float night = 0;                  // 0 by day, 1 at night: lamps glow in proportion

    static constexpr int kMaxExtra = 4, kMaxSimFill = 2;
    std::array<DirectionalLight, kMaxExtra> extra{};
    int extra_count = 0;
    std::array<DirectionalLight, kMaxSimFill> sim_fill{};
    int sim_fill_count = 0;
    // The sun lights both sides of a surface alike (genie's own simple light).
    bool two_sided = true;
    // Light times the material's diffuse color is clamped to 1 per channel.
    bool saturate = false;
    // Neighbourhood terrain takes its light from the game's light map
    // (TerrainRenderer::LightMap) instead of the lights.
    bool terrain_light_map = false;
};

// The light at `hour` (0..24, fractional) on a lot. With the game's lighting
// states loaded (set_lighting_states), its "day" and "night" states, eased
// into each other around sunrise (6) and sunset (20). Without them, genie's
// own: warm light around sunrise and sunset, a dim blue moonlight between.
Lighting lighting_at(float hour);

// The light of the neighbourhood view: the game's "neighbourhood" state, or
// noon of lighting_at without it.
Lighting neighborhood_lighting();

// How bright the scene is overall, 1 by day: for unlit surfaces (shadows,
// water) that should still darken at night. A side-on lit surface's light,
// relative to noon.
float brightness(const Lighting& lighting);

// Lamps that are on at night: where they are in scene space, how far their
// light reaches, and how strong it is (1 for one in a room).
struct PointLight {
    Vec3 position;
    float radius = 4;
    float strength = 1;
};

// One of the game's lighting states (a `lightingState` block of
// TSData/Res/Lights/Lighting.txt). Directions are the game's (Z up), toward
// the light.
struct LightingState {
    struct Light {
        std::string name; // sun, sky, fill1, simFill1...
        Vec3 direction;
        Vec3 color{1, 1, 1};
        float intensity = 1;
    };
    std::string name;
    Vec3 skylight{0, 0, 0}; // color times intensity
    std::vector<Light> lights;
    float projective_shadow = 1; // strength of the shadows under objects
    // Lighting set to Low in the options: one flat light, times `flat_objects`.
    Vec3 flat_shade{0, 0, 0};
    float flat_objects = 1;
    uint32_t light_map = 0;      // instance of the light map image, 0 for none
};

// Parses the game's lighting file: `set` variables, `define` macros (skipped),
// and `lightingState <name> [: <parent>] ... end` blocks, a child starting as a
// copy of its parent. Unknown commands are ignored. Keys are lowercase.
std::map<std::string, LightingState> parse_lighting_states(std::string_view text);

// The states lighting_at and neighborhood_lighting use from now on (shared by
// the whole program; empty puts back genie's own light).
void set_lighting_states(std::map<std::string, LightingState> states);
const LightingState* lighting_state(std::string_view name);

// A lighting state as renderer light; `flat` gives its Low lighting (the
// options' Lighting: Low), one even light without direction.
Lighting lighting_from_state(const LightingState& state, bool flat = false);

// The options' Lighting setting: 0 Low (flat), 1 Medium, 2 High. Low takes
// effect with the game's lighting states loaded.
void set_lighting_quality(int quality);
int lighting_quality();
// Between two lights: `t` 0 is `a`, 1 is `b`; lights are matched by position.
Lighting mix(const Lighting& a, const Lighting& b, float t);

// GLSL shared by the renderers: uniforms and
//   vec3 scene_light(vec3 normal, vec3 world, float is_sim)
// which returns the light falling on a surface (before lamps). Every program
// that includes it gets its uniforms from set_light_uniforms.
extern const char* const kSceneLightGlsl;
// `source` with kSceneLightGlsl put in after its #version line.
std::string with_scene_light(const char* source);
// `eye` is the camera in homogeneous scene coordinates (w 0 for a camera at
// infinity), as eye_of(view_proj) gives it.
void set_light_uniforms(unsigned program, const Lighting& lighting, const float eye[4]);
void eye_of(const Mat4& view_proj, float eye[4]);

} // namespace genie::gfx
