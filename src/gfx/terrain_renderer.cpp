#include "gfx/terrain_renderer.h"

#include "gfx/gl.h"
#include "gfx/renderer2d.h"

#include <algorithm>
#include <vector>

namespace genie::gfx {
namespace {

const char* kTerrainVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
uniform mat4 u_vp;
out vec3 v_normal;
out float v_height;
out vec2 v_uv;
out vec2 v_ground;
out vec3 v_world;
void main() {
    v_normal = a_normal;
    v_world = a_pos;
    v_ground = a_pos.xz;
    v_height = a_pos.y;
    v_uv = a_pos.xz / 40.0;
    gl_Position = u_vp * vec4(a_pos, 1.0);
}
)";

// Blends the game's own terrain textures by height above sea level and slope.
// Any texture that failed to load falls back to a neutral flat color.
const char* kTerrainFS = R"(#version 450 core
in vec3 v_normal;
in float v_height;
in vec2 v_uv;
in vec2 v_ground;
in vec3 v_world;
uniform vec4 u_cutout;
uniform float u_night;
uniform vec4 u_points[32];
uniform int u_point_count;
uniform float u_sea;
uniform vec3 u_has;
uniform float u_light_map;
uniform sampler2D u_smooth;
uniform sampler2D u_rough;
uniform sampler2D u_beach;
uniform sampler2D u_map;
out vec4 o_color;
void main() {
    if (all(greaterThan(v_ground, u_cutout.xy)) && all(lessThan(v_ground, u_cutout.zw))) discard;
    vec3 n = normalize(v_normal);
    float h = v_height - u_sea;
    vec3 sand = u_has.z > 0.5 ? texture(u_beach, v_uv).rgb : vec3(0.76, 0.70, 0.50);
    vec3 grass = u_has.x > 0.5 ? texture(u_smooth, v_uv).rgb : vec3(0.33, 0.52, 0.25);
    vec3 rock = u_has.y > 0.5 ? texture(u_rough, v_uv * 0.5).rgb : vec3(0.50, 0.47, 0.44);
    vec3 c = mix(sand, grass, smoothstep(2.0, 12.0, h));
    c = mix(c, rock, smoothstep(0.55, 0.85, 1.0 - n.y));
    c = mix(c, rock, smoothstep(120.0, 260.0, h));
    vec3 light;
    if (u_light_map > 0.5) {
        // The game's neighbourhood light map: its colour for each way the
        // ground faces, looked up by the normal's slope along x and y.
        light = texture(u_map, 0.5 + 0.5 * vec2(n.x, n.z)).rgb;
    } else if (u_two_sided > 0.5) {
        // A little more contrast than objects get: 0.35 + 0.75 * diffuse at noon.
        float diffuse = max(dot(n, normalize(u_light)), 0.0);
        light = u_ambient * (0.35 / 0.45) + u_sun * (0.75 / 0.65) * diffuse;
    } else {
        light = scene_light(n, v_world, 0.0);
    }
    // Lamps at night, as on objects and lot ground.
    for (int i = 0; i < u_point_count; ++i) {
        float fall = clamp(1.0 - length(u_points[i].xyz - v_world) / u_points[i].w, 0.0, 1.0);
        light += vec3(1.0, 0.82, 0.58) * (0.9 * u_night * fall * fall);
    }
    o_color = vec4(c * (u_saturate > 0.5 ? min(light, vec3(1.0)) : light), 1.0);
}
)";

const char* kWaterVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
uniform mat4 u_vp;
out vec3 v_world;
void main() {
    v_world = a_pos;
    gl_Position = u_vp * vec4(a_pos, 1.0);
}
)";

const char* kWaterFS = R"(#version 450 core
in vec3 v_world;
uniform vec3 u_eye;
uniform vec3 u_sky;
uniform float u_bright;
out vec4 o_color;
void main() {
    vec3 view = normalize(u_eye - v_world);
    float fresnel = pow(1.0 - max(view.y, 0.0), 3.0);
    vec3 deep = vec3(0.10, 0.28, 0.42) * u_bright;
    vec3 sky = u_sky * 1.07;
    o_color = vec4(mix(deep, sky, fresnel), 0.75);
}
)";

} // namespace

TerrainRenderer::~TerrainRenderer()
{
    release_mesh();
    for (unsigned& t : m_textures) {
        if (t) gl::DeleteTextures(1, &t);
    }
    if (m_water_vbo) gl::DeleteBuffers(1, &m_water_vbo);
    if (m_water_vao) gl::DeleteVertexArrays(1, &m_water_vao);
    if (m_program) gl::DeleteProgram(m_program);
    if (m_water_program) gl::DeleteProgram(m_water_program);
}

bool TerrainRenderer::init(std::string& error)
{
    const std::string fs = with_scene_light(kTerrainFS);
    m_program = compile_program(kTerrainVS, fs.c_str(), error);
    if (!m_program) return false;
    m_water_program = compile_program(kWaterVS, kWaterFS, error);
    if (!m_water_program) return false;
    m_u_vp = gl::GetUniformLocation(m_program, "u_vp");
    m_u_sea = gl::GetUniformLocation(m_program, "u_sea");
    m_u_has = gl::GetUniformLocation(m_program, "u_has");
    gl::UseProgram(m_program);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_smooth"), 0);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_rough"), 1);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_beach"), 2);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_map"), 3);
    m_uw_vp = gl::GetUniformLocation(m_water_program, "u_vp");
    m_uw_eye = gl::GetUniformLocation(m_water_program, "u_eye");
    return true;
}

void TerrainRenderer::set_texture(Slot slot, int width, int height, const std::vector<uint8_t>& rgba)
{
    unsigned& tex = m_textures[slot];
    if (!tex) gl::GenTextures(1, &tex);
    gl::BindTexture(gl::TEXTURE_2D, tex);
    gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, rgba.data());
    gl::GenerateMipmap(gl::TEXTURE_2D);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR_MIPMAP_LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::REPEAT));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::REPEAT));
    if (slot == LightMap) {
        // Looked up by slope, edge to edge: no repeat, no blur between sizes.
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
    }
    m_has[slot] = true;
}

void TerrainRenderer::release_mesh()
{
    if (m_ibo) gl::DeleteBuffers(1, &m_ibo);
    if (m_vbo) gl::DeleteBuffers(1, &m_vbo);
    if (m_vao) gl::DeleteVertexArrays(1, &m_vao);
    m_ibo = m_vbo = m_vao = 0;
    m_index_count = 0;
}

void TerrainRenderer::upload(const NeighborhoodTerrain& t)
{
    release_mesh();
    const float g = NeighborhoodTerrain::kGridSize;
    const int w = t.grid_w, h = t.grid_h;

    struct V {
        float px, py, pz, nx, ny, nz;
    };
    std::vector<V> verts(static_cast<size_t>(w) * h);
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            const float hl = t.height_at(std::max(x - 1, 0), z);
            const float hr = t.height_at(std::min(x + 1, w - 1), z);
            const float hd = t.height_at(x, std::max(z - 1, 0));
            const float hu = t.height_at(x, std::min(z + 1, h - 1));
            const Vec3 n = normalize({hl - hr, 2 * g, hd - hu});
            verts[static_cast<size_t>(z) * w + x] = {x * g, t.height_at(x, z), z * g, n.x, n.y, n.z};
        }
    }
    std::vector<uint32_t> idx;
    idx.reserve(static_cast<size_t>(w - 1) * (h - 1) * 6);
    for (int z = 0; z + 1 < h; ++z) {
        for (int x = 0; x + 1 < w; ++x) {
            const uint32_t a = z * w + x, b = a + 1, c = a + w, d = c + 1;
            idx.insert(idx.end(), {a, c, b, b, c, d});
        }
    }

    gl::GenVertexArrays(1, &m_vao);
    gl::GenBuffers(1, &m_vbo);
    gl::GenBuffers(1, &m_ibo);
    gl::BindVertexArray(m_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(verts.size() * sizeof(V)), verts.data(), gl::STATIC_DRAW);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, m_ibo);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(idx.size() * 4), idx.data(), gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, sizeof(V), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 3, gl::FLOAT, gl::FALSE_, sizeof(V), reinterpret_cast<void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);
    m_index_count = static_cast<int>(idx.size());

    const float sx = (w - 1) * g, sz = (h - 1) * g;
    m_center = {sx / 2, t.sea_level, sz / 2};
    m_extent = std::max(sx, sz);
    m_sea_level = t.sea_level;

    // Water plane extends past the terrain edges.
    const float pad = m_extent;
    const float y = t.sea_level;
    const float water[] = {-pad, y, -pad, sx + pad, y, -pad, sx + pad, y, sz + pad, -pad, y, -pad, sx + pad, y, sz + pad, -pad, y, sz + pad};
    if (!m_water_vao) {
        gl::GenVertexArrays(1, &m_water_vao);
        gl::GenBuffers(1, &m_water_vbo);
    }
    gl::BindVertexArray(m_water_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_water_vbo);
    gl::BufferData(gl::ARRAY_BUFFER, sizeof(water), water, gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, 3 * sizeof(float), nullptr);
    gl::BindVertexArray(0);
}

void TerrainRenderer::draw(const Mat4& vp, const Vec3& eye)
{
    draw_ground(vp, Lighting{});
    draw_water(vp, eye, Lighting{});
}

void TerrainRenderer::draw_ground(const Mat4& vp, const Lighting& lighting, const std::vector<PointLight>& lamps)
{
    if (!loaded()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);

    gl::UseProgram(m_program);
    gl::UniformMatrix4fv(m_u_vp, 1, gl::FALSE_, vp.m);
    gl::Uniform1f(m_u_sea, m_sea_level);
    gl::Uniform4f(gl::GetUniformLocation(m_program, "u_cutout"), m_cutout[0], m_cutout[1], m_cutout[2], m_cutout[3]);
    float eye[4];
    eye_of(vp, eye);
    set_light_uniforms(m_program, lighting, eye);
    gl::Uniform1f(gl::GetUniformLocation(m_program, "u_light_map"), lighting.terrain_light_map && m_has[LightMap] ? 1.0f : 0.0f);
    const int count = lighting.night > 0.01f ? static_cast<int>(std::min<size_t>(lamps.size(), 32)) : 0;
    if (count > 0) {
        float points[32 * 4];
        for (int i = 0; i < count; ++i) {
            const PointLight& l = lamps[static_cast<size_t>(i)];
            points[i * 4 + 0] = l.position.x;
            points[i * 4 + 1] = l.position.y;
            points[i * 4 + 2] = l.position.z;
            points[i * 4 + 3] = l.radius;
        }
        gl::Uniform4fv(gl::GetUniformLocation(m_program, "u_points"), count, points);
    }
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_point_count"), count);
    gl::Uniform1f(gl::GetUniformLocation(m_program, "u_night"), lighting.night);
    gl::Uniform3f(m_u_has, m_has[Smooth] ? 1.0f : 0.0f, m_has[Rough] ? 1.0f : 0.0f, m_has[Beach] ? 1.0f : 0.0f);
    for (int i = 0; i < SlotCount; ++i) {
        gl::ActiveTexture(gl::TEXTURE0 + i);
        gl::BindTexture(gl::TEXTURE_2D, m_textures[i]);
    }
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindVertexArray(m_vao);
    gl::DrawElements(gl::TRIANGLES, m_index_count, gl::UNSIGNED_INT, nullptr);
    gl::BindVertexArray(0);
}

void TerrainRenderer::draw_water(const Mat4& vp, const Vec3& eye, const Lighting& lighting)
{
    if (!loaded()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::Enable(gl::BLEND);
    gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    gl::UseProgram(m_water_program);
    gl::UniformMatrix4fv(m_uw_vp, 1, gl::FALSE_, vp.m);
    gl::Uniform3f(m_uw_eye, eye.x, eye.y, eye.z);
    gl::Uniform3f(gl::GetUniformLocation(m_water_program, "u_sky"), lighting.sky.x, lighting.sky.y, lighting.sky.z);
    gl::Uniform1f(gl::GetUniformLocation(m_water_program, "u_bright"), brightness(lighting));
    gl::BindVertexArray(m_water_vao);
    gl::DrawArrays(gl::TRIANGLES, 0, 6);
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::DEPTH_TEST);
}

} // namespace genie::gfx
