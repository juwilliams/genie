#include "gfx/lighting.h"

#include "gfx/gl.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace genie::gfx {
namespace {

constexpr float kPi = 3.14159265f;
constexpr float kSunrise = 6.0f, kSunset = 20.0f;

float smoothstep(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

Vec3 mix3(const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }

// The game's Z-up direction in scene space (Y up).
Vec3 to_scene(const Vec3& v) { return {v.x, v.z, v.y}; }

std::map<std::string, LightingState>& loaded_states()
{
    static std::map<std::string, LightingState> states;
    return states;
}

// How far the sun is above the horizon at `hour`: a half sine from sunrise to
// sunset, negative through the night.
float sun_elevation(float hour, float* across = nullptr)
{
    hour = std::fmod(std::fmod(hour, 24.0f) + 24.0f, 24.0f);
    const float t = (hour - kSunrise) / (kSunset - kSunrise);
    if (across) *across = std::clamp(t, 0.0f, 1.0f);
    if (t >= 0 && t <= 1) return std::sin(kPi * t);
    const float night_length = 24.0f - (kSunset - kSunrise);
    const float since_sunset = std::fmod(hour - kSunset + 24.0f, 24.0f);
    return -std::sin(kPi * since_sunset / night_length);
}

float night_of(float elevation) { return 1.0f - smoothstep(-0.05f, 0.12f, elevation); }

Vec3 sky_of(float night) { return mix3(Vec3{0.55f, 0.70f, 0.85f}, Vec3{0.04f, 0.06f, 0.14f}, night); }

// genie's own light, for installs whose lighting file can't be read.
Lighting own_lighting_at(float hour)
{
    float across = 0;
    const float elevation = sun_elevation(hour, &across);
    const float day = smoothstep(-0.12f, 0.25f, elevation);  // 0 at night, 1 by day
    const float warm = 1.0f - smoothstep(0.0f, 0.45f, elevation); // low sun is orange

    Lighting out;
    // East to west across the sky, a little to the south; at night the
    // moon stands high.
    const Vec3 sun_dir = normalize(Vec3{0.9f * std::cos(kPi * across), std::max(elevation, 0.15f), 0.3f});
    const Vec3 moon_dir = normalize(Vec3{-0.3f, 0.9f, 0.4f});
    out.direction = day > 0.5f ? sun_dir : moon_dir;

    const Vec3 noon{0.65f, 0.65f, 0.65f};
    const Vec3 sunset{0.75f, 0.42f, 0.22f};
    const Vec3 moon{0.10f, 0.12f, 0.20f};
    const Vec3 sunlight = mix3(noon, sunset, warm * day);
    // Dusk dims the sun to nothing before the moon takes over.
    const float fade = day > 0.5f ? day : 1.0f - day;
    out.sun = (day > 0.5f ? sunlight : moon) * std::clamp(fade * 2 - 1, 0.0f, 1.0f);

    out.ambient = mix3(Vec3{0.13f, 0.15f, 0.26f}, mix3(Vec3{0.45f, 0.45f, 0.45f}, Vec3{0.45f, 0.36f, 0.34f}, warm), day);
    out.sky = mix3(Vec3{0.04f, 0.06f, 0.14f}, mix3(Vec3{0.55f, 0.70f, 0.85f}, Vec3{0.88f, 0.56f, 0.42f}, warm), day);
    out.night = night_of(elevation);
    return out;
}

// --- Lighting.txt ---------------------------------------------------------

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

// A line split into words, with "(a, b, c)" kept as one word.
std::vector<std::string> words_of(std::string_view line)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        if (i >= line.size()) break;
        size_t j = i;
        if (line[i] == '(') {
            j = line.find(')', i);
            j = j == std::string_view::npos ? line.size() : j + 1;
        } else {
            while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j]))) ++j;
        }
        out.emplace_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

std::optional<float> number(std::string_view s)
{
    s = trim(s);
    if (s.empty()) return std::nullopt;
    std::string text(s);
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == text.c_str()) return std::nullopt;
    return v;
}

std::optional<uint32_t> hex_or_int(std::string_view s)
{
    s = trim(s);
    uint32_t v = 0;
    const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    const char* b = s.data() + (hex ? 2 : 0);
    auto [p, ec] = std::from_chars(b, s.data() + s.size(), v, hex ? 16 : 10);
    if (ec != std::errc{}) return std::nullopt;
    return v;
}

std::optional<Vec3> vector_of(std::string_view s)
{
    s = trim(s);
    if (s.size() < 2 || s.front() != '(' || s.back() != ')') return std::nullopt;
    s = s.substr(1, s.size() - 2);
    float v[3];
    for (int i = 0; i < 3; ++i) {
        const size_t comma = s.find(',');
        if (i < 2 && comma == std::string_view::npos) return std::nullopt;
        auto n = number(i < 2 ? s.substr(0, comma) : s);
        if (!n) return std::nullopt;
        v[i] = *n;
        if (i < 2) s.remove_prefix(comma + 1);
    }
    return Vec3{v[0], v[1], v[2]};
}

} // namespace

std::map<std::string, LightingState> parse_lighting_states(std::string_view text)
{
    std::map<std::string, LightingState> states;
    std::map<std::string, std::string> vars;
    LightingState* current = nullptr;
    bool in_define = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string_view::npos) eol = text.size();
        std::string_view line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (const size_t hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        line = trim(line);
        if (line.empty()) continue;
        std::vector<std::string> w = words_of(line);
        // $variables stand for what `set` gave them.
        for (std::string& word : w) {
            if (word.size() > 1 && word[0] == '$') {
                if (auto it = vars.find(lower(std::string_view(word).substr(1))); it != vars.end()) word = it->second;
            }
        }
        const std::string cmd = lower(w[0]);
        if (in_define) {
            if (cmd == "enddef") in_define = false;
            continue;
        }
        if (cmd == "define") {
            in_define = true;
            continue;
        }
        if (!current) {
            if ((cmd == "set" || cmd == "setf" || cmd == "seti" || cmd == "setb") && w.size() >= 3) {
                vars[lower(w[1])] = w[2];
            } else if (cmd == "lightingstate" && w.size() >= 2) {
                // "name : parent" or "name: parent".
                std::string name = w[1];
                std::string parent;
                if (name.ends_with(':')) {
                    name.pop_back();
                    if (w.size() >= 3) parent = w[2];
                } else if (w.size() >= 4 && w[2] == ":") {
                    parent = w[3];
                }
                LightingState state;
                if (!parent.empty()) {
                    if (auto it = states.find(lower(parent)); it != states.end()) state = it->second;
                }
                state.name = name;
                current = &states[lower(name)];
                *current = std::move(state);
            }
            continue;
        }
        if (cmd == "end") {
            current = nullptr;
        } else if (cmd == "skylight" && w.size() >= 2) {
            const auto color = vector_of(w[1]);
            const float strength = w.size() >= 3 ? number(w[2]).value_or(1.0f) : 1.0f;
            if (color) current->skylight = *color * strength;
        } else if (cmd == "light" && w.size() >= 4) {
            const auto dir = vector_of(w[2]);
            const auto color = vector_of(w[3]);
            if (!dir || !color) continue;
            LightingState::Light light;
            light.name = lower(w[1]);
            light.direction = *dir;
            light.color = *color;
            light.intensity = w.size() >= 5 ? number(w[4]).value_or(1.0f) : 1.0f;
            auto same = std::find_if(current->lights.begin(), current->lights.end(),
                [&](const LightingState::Light& l) { return l.name == light.name; });
            if (same != current->lights.end()) *same = std::move(light);
            else current->lights.push_back(std::move(light));
        } else if (cmd == "projectiveshadowstrength" && w.size() >= 2) {
            current->projective_shadow = number(w[1]).value_or(current->projective_shadow);
        } else if (cmd == "flatshade" && w.size() >= 2) {
            // flatShade (r, g, b) strength [-sims s] [-objects s] [-indoors s]
            const auto color = vector_of(w[1]);
            const float strength = w.size() >= 3 ? number(w[2]).value_or(1.0f) : 1.0f;
            if (color) current->flat_shade = *color * strength;
            current->flat_objects = 1;
            for (size_t i = 3; i + 1 < w.size(); ++i) {
                if (lower(w[i]) == "-objects") current->flat_objects = number(w[i + 1]).value_or(1.0f);
            }
        } else if (cmd == "lightmap" && w.size() >= 2) {
            current->light_map = hex_or_int(w[1]).value_or(0);
        }
    }
    return states;
}

void set_lighting_states(std::map<std::string, LightingState> states) { loaded_states() = std::move(states); }

const LightingState* lighting_state(std::string_view name)
{
    const auto& states = loaded_states();
    auto it = states.find(lower(name));
    return it == states.end() ? nullptr : &it->second;
}

int& quality_setting()
{
    static int quality = 2;
    return quality;
}

void set_lighting_quality(int quality) { quality_setting() = std::clamp(quality, 0, 2); }
int lighting_quality() { return quality_setting(); }

Lighting lighting_from_state(const LightingState& state, bool flat)
{
    Lighting out;
    out.two_sided = false;
    out.saturate = true;
    if (flat && (state.flat_shade.x > 0 || state.flat_shade.y > 0 || state.flat_shade.z > 0)) {
        out.ambient = state.flat_shade * state.flat_objects;
        out.sun = {0, 0, 0};
        out.terrain_light_map = state.light_map != 0;
        return out;
    }
    out.ambient = state.skylight;
    out.sun = {0, 0, 0};
    bool have_sun = false;
    for (const LightingState::Light& l : state.lights) {
        const DirectionalLight light{normalize(to_scene(l.direction)), l.color * l.intensity};
        if (!have_sun && l.name == "sun") {
            out.direction = light.direction;
            out.sun = light.color;
            have_sun = true;
        } else if (l.name.starts_with("simfill")) {
            if (out.sim_fill_count < Lighting::kMaxSimFill) out.sim_fill[static_cast<size_t>(out.sim_fill_count++)] = light;
        } else if (out.extra_count < Lighting::kMaxExtra) {
            out.extra[static_cast<size_t>(out.extra_count++)] = light;
        }
    }
    out.terrain_light_map = state.light_map != 0;
    return out;
}

Lighting mix(const Lighting& a, const Lighting& b, float t)
{
    Lighting out = t < 0.5f ? a : b;
    // Directions swing over (normalized again), colors blend; a light only
    // one side has fades in or out from black.
    out.direction = normalize(mix3(a.direction, b.direction, t));
    out.sun = mix3(a.sun, b.sun, t);
    out.ambient = mix3(a.ambient, b.ambient, t);
    out.sky = mix3(a.sky, b.sky, t);
    out.night = a.night + (b.night - a.night) * t;
    auto blend = [t](const auto& la, int na, const auto& lb, int nb, auto& lo, int& no) {
        no = std::max(na, nb);
        for (int i = 0; i < no; ++i) {
            const size_t k = static_cast<size_t>(i);
            const DirectionalLight x = i < na ? la[k] : DirectionalLight{lb[k].direction, {}};
            const DirectionalLight y = i < nb ? lb[k] : DirectionalLight{la[k].direction, {}};
            lo[k] = {normalize(mix3(x.direction, y.direction, t)), mix3(x.color, y.color, t)};
        }
    };
    blend(a.extra, a.extra_count, b.extra, b.extra_count, out.extra, out.extra_count);
    blend(a.sim_fill, a.sim_fill_count, b.sim_fill, b.sim_fill_count, out.sim_fill, out.sim_fill_count);
    return out;
}

Lighting lighting_at(float hour)
{
    const LightingState* day = lighting_state("day");
    const LightingState* night_state = lighting_state("night");
    if (!day || !night_state) return own_lighting_at(hour);
    // The game has only day and night (its morning and evening states are
    // unused); one eases into the other as the sun sets and rises.
    const float elevation = sun_elevation(hour);
    const float night = night_of(elevation);
    // The light changes over about an hour and a half of game time either
    // side of sunset and sunrise (the lamps come on in the middle of it).
    const float blend = 1.0f - smoothstep(-0.2f, 0.25f, elevation);
    const bool flat = lighting_quality() == 0;
    Lighting a = lighting_from_state(*day, flat), b = lighting_from_state(*night_state, flat);
    a.sky = sky_of(0);
    b.sky = sky_of(1);
    a.night = 0;
    b.night = 1;
    Lighting out = mix(a, b, blend);
    out.night = night;
    return out;
}

Lighting neighborhood_lighting()
{
    const LightingState* hood = lighting_state("neighbourhood");
    if (!hood) hood = lighting_state("neighborhood");
    if (!hood) return own_lighting_at(12);
    Lighting out = lighting_from_state(*hood, lighting_quality() == 0);
    out.sky = sky_of(0);
    out.night = 0;
    return out;
}

float brightness(const Lighting& lighting)
{
    Vec3 side = lighting.ambient + lighting.sun * 0.6f;
    for (int i = 0; i < lighting.extra_count; ++i) side = side + lighting.extra[static_cast<size_t>(i)].color * 0.3f;
    if (lighting.saturate) side = {std::min(side.x, 1.0f), std::min(side.y, 1.0f), std::min(side.z, 1.0f)};
    return std::min(1.0f, (side.x + side.y + side.z) / 3.0f / 0.84f);
}

// --- Shaders ----------------------------------------------------------------

const char* const kSceneLightGlsl = R"(
uniform vec3 u_light;
uniform vec3 u_sun;
uniform vec3 u_ambient;
uniform vec4 u_extra_dir[4];
uniform vec4 u_extra_color[4];
uniform int u_extra_count;
uniform vec4 u_fill_dir[2];
uniform vec4 u_fill_color[2];
uniform int u_fill_count;
uniform float u_two_sided;
uniform float u_saturate;
uniform vec4 u_eye;
vec3 scene_light(vec3 n, vec3 world, float is_sim) {
    n = normalize(n);
    float d = dot(n, normalize(u_light));
    if (u_two_sided > 0.5) return u_ambient + u_sun * abs(d);
    // Light reaches the side of a surface that faces it; meshes are drawn
    // from both sides, so the side seen is the one lit.
    vec3 view = u_eye.xyz - world * u_eye.w;
    if (dot(n, view) < 0.0) { n = -n; d = -d; }
    vec3 light = u_ambient + u_sun * max(d, 0.0);
    for (int i = 0; i < u_extra_count; ++i) light += u_extra_color[i].rgb * max(dot(n, u_extra_dir[i].xyz), 0.0);
    if (is_sim > 0.5) {
        for (int i = 0; i < u_fill_count; ++i) light += u_fill_color[i].rgb * max(dot(n, u_fill_dir[i].xyz), 0.0);
    }
    return light;
}
// A surface's colour factor from its light and material colour: the game's
// vertex lighting stops at 1.
vec3 lit_factor(vec3 light, vec3 diffuse) {
    vec3 k = light * diffuse;
    return u_saturate > 0.5 ? min(k, vec3(1.0)) : k;
}
)";

std::string with_scene_light(const char* source)
{
    std::string s(source);
    const size_t eol = s.find('\n');
    s.insert(eol == std::string::npos ? s.size() : eol + 1, kSceneLightGlsl);
    return s;
}

void eye_of(const Mat4& view_proj, float eye[4])
{
    // The camera is the point the projection sends to (0, 0, c, 0).
    const Mat4 inv = view_proj.inverse();
    for (int r = 0; r < 4; ++r) eye[r] = inv.m[8 + r];
    if (eye[3] < 0) {
        for (int r = 0; r < 4; ++r) eye[r] = -eye[r];
    }
    if (std::abs(eye[3]) > 1e-12f) {
        for (int r = 0; r < 3; ++r) eye[r] /= eye[3];
        eye[3] = 1;
    }
}

void set_light_uniforms(unsigned program, const Lighting& lighting, const float eye[4])
{
    auto loc = [program](const char* name) { return gl::GetUniformLocation(program, name); };
    gl::Uniform3f(loc("u_light"), lighting.direction.x, lighting.direction.y, lighting.direction.z);
    gl::Uniform3f(loc("u_sun"), lighting.sun.x, lighting.sun.y, lighting.sun.z);
    gl::Uniform3f(loc("u_ambient"), lighting.ambient.x, lighting.ambient.y, lighting.ambient.z);
    float dirs[4 * Lighting::kMaxExtra] = {}, colors[4 * Lighting::kMaxExtra] = {};
    for (int i = 0; i < lighting.extra_count; ++i) {
        const DirectionalLight& l = lighting.extra[static_cast<size_t>(i)];
        dirs[i * 4 + 0] = l.direction.x, dirs[i * 4 + 1] = l.direction.y, dirs[i * 4 + 2] = l.direction.z;
        colors[i * 4 + 0] = l.color.x, colors[i * 4 + 1] = l.color.y, colors[i * 4 + 2] = l.color.z;
    }
    gl::Uniform4fv(loc("u_extra_dir"), Lighting::kMaxExtra, dirs);
    gl::Uniform4fv(loc("u_extra_color"), Lighting::kMaxExtra, colors);
    gl::Uniform1i(loc("u_extra_count"), lighting.extra_count);
    float fdirs[4 * Lighting::kMaxSimFill] = {}, fcolors[4 * Lighting::kMaxSimFill] = {};
    for (int i = 0; i < lighting.sim_fill_count; ++i) {
        const DirectionalLight& l = lighting.sim_fill[static_cast<size_t>(i)];
        fdirs[i * 4 + 0] = l.direction.x, fdirs[i * 4 + 1] = l.direction.y, fdirs[i * 4 + 2] = l.direction.z;
        fcolors[i * 4 + 0] = l.color.x, fcolors[i * 4 + 1] = l.color.y, fcolors[i * 4 + 2] = l.color.z;
    }
    gl::Uniform4fv(loc("u_fill_dir"), Lighting::kMaxSimFill, fdirs);
    gl::Uniform4fv(loc("u_fill_color"), Lighting::kMaxSimFill, fcolors);
    gl::Uniform1i(loc("u_fill_count"), lighting.sim_fill_count);
    gl::Uniform1f(loc("u_two_sided"), lighting.two_sided ? 1.0f : 0.0f);
    gl::Uniform1f(loc("u_saturate"), lighting.saturate ? 1.0f : 0.0f);
    gl::Uniform4f(loc("u_eye"), eye[0], eye[1], eye[2], eye[3]);
}

} // namespace genie::gfx
