#include "gfx/lot_terrain_renderer.h"

#include "gfx/gl.h"
#include "gfx/renderer2d.h"

#include <algorithm>

namespace genie::gfx {
namespace {

const char* kGroundVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
uniform mat4 u_vp;
uniform mat4 u_world;
out vec3 v_lot;
out vec3 v_normal;
out vec3 v_world;
void main() {
    v_lot = a_pos;
    v_normal = mat3(u_world) * a_normal;
    vec4 world = u_world * vec4(a_pos, 1.0);
    v_world = world.xyz;
    gl_Position = u_vp * world;
}
)";

// The base texture repeats every four tiles, and so do the painted ones;
// each paint's mask has four coverage points per tile.
const char* kGroundFS = R"(#version 450 core
in vec3 v_lot;
in vec3 v_normal;
in vec3 v_world;
uniform sampler2D u_base;
uniform sampler2DArray u_paints;
uniform sampler2DArray u_masks;
uniform int u_count;
uniform vec2 u_mask_size;
uniform float u_night;
uniform vec4 u_points[32];
uniform int u_point_count;
out vec4 o_color;
void main() {
    vec2 uv = v_lot.yx / 4.0;
    vec3 c = texture(u_base, uv).rgb;
    vec2 m = (v_lot.xy * 4.0 + 0.5) / u_mask_size;
    for (int i = 0; i < u_count; ++i) {
        float a = texture(u_masks, vec3(m, float(i))).r;
        if (a > 0.002) c = mix(c, texture(u_paints, vec3(uv, float(i))).rgb, a);
    }
    vec3 light = scene_light(v_normal, v_world, 0.0);
    // Lamps at night, as on objects.
    for (int i = 0; i < u_point_count; ++i) {
        float fall = clamp(1.0 - length(u_points[i].xyz - v_world) / u_points[i].w, 0.0, 1.0);
        light += vec3(1.0, 0.82, 0.58) * (0.9 * u_night * fall * fall);
    }
    o_color = vec4(c * (u_saturate > 0.5 ? min(light, vec3(1.0)) : light), 1.0);
}
)";

const char* kWaterVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
uniform mat4 u_vp;
uniform mat4 u_world;
out vec3 v_lot;
out vec3 v_scene;
void main() {
    v_lot = a_pos;
    vec4 p = u_world * vec4(a_pos, 1.0);
    v_scene = p.xyz;
    gl_Position = u_vp * p;
}
)";

// Small moving ripples tilt the surface; it is more see-through looking
// straight down and reflects more of the sky at a glance, with a sun glint.
const char* kWaterFS = R"(#version 450 core
in vec3 v_lot;
in vec3 v_scene;
uniform mat4 u_world;
uniform vec3 u_eye;
uniform vec3 u_light;
uniform vec3 u_sky;
uniform float u_bright;
uniform float u_sun_amount;
uniform float u_time;
out vec4 o_color;
void main() {
    vec2 p = v_lot.xy;
    float t = u_time;
    vec2 slope = vec2(0.0);
    slope += 0.060 * vec2(cos(p.x * 3.1 + t * 1.30), 0.0);
    slope += 0.050 * vec2(0.0, cos(p.y * 2.7 - t * 1.10));
    slope += 0.035 * vec2(cos(dot(p, vec2(4.3, 3.7)) + t * 1.90)) * vec2(4.3, 3.7) / 5.7;
    slope += 0.025 * vec2(cos(dot(p, vec2(-6.1, 5.2)) - t * 2.30)) * vec2(-6.1, 5.2) / 8.0;
    vec3 n = normalize(mat3(u_world) * normalize(vec3(-slope, 1.0)));
    vec3 view = normalize(u_eye - v_scene);
    float facing = max(dot(view, n), 0.0);
    float fresnel = 0.08 + 0.92 * pow(1.0 - facing, 4.0);
    vec3 body = vec3(0.10, 0.42, 0.55) * u_bright;
    vec3 sky = u_sky * 1.1;
    vec3 c = mix(body, sky, fresnel);
    float glint = pow(max(dot(reflect(-normalize(u_light), n), view), 0.0), 80.0);
    glint *= u_sun_amount;
    c += vec3(1.0, 0.97, 0.9) * glint * 0.8;
    o_color = vec4(c, clamp(0.45 + 0.5 * fresnel + glint, 0.0, 0.95));
}
)";

// Bilinear resize to a common size, for the texture array.
std::vector<uint8_t> resized(const LotTerrainRenderer::Image& src, int w, int h)
{
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 255);
    if (src.width <= 0 || src.height <= 0 || src.rgba.size() < static_cast<size_t>(src.width) * src.height * 4) return out;
    if (src.width == w && src.height == h) return src.rgba;
    for (int y = 0; y < h; ++y) {
        const float sy = (static_cast<float>(y) + 0.5f) * static_cast<float>(src.height) / static_cast<float>(h) - 0.5f;
        const int y0 = std::clamp(static_cast<int>(sy), 0, src.height - 1), y1 = std::min(y0 + 1, src.height - 1);
        const float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);
        for (int x = 0; x < w; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * static_cast<float>(src.width) / static_cast<float>(w) - 0.5f;
            const int x0 = std::clamp(static_cast<int>(sx), 0, src.width - 1), x1 = std::min(x0 + 1, src.width - 1);
            const float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);
            for (int c = 0; c < 4; ++c) {
                auto at = [&](int xx, int yy) { return static_cast<float>(src.rgba[(static_cast<size_t>(yy) * src.width + xx) * 4 + c]); };
                const float v = (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
                out[(static_cast<size_t>(y) * w + x) * 4 + c] = static_cast<uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f));
            }
        }
    }
    return out;
}

void repeat_mipmapped(GLenum target)
{
    gl::TexParameteri(target, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR_MIPMAP_LINEAR));
    gl::TexParameteri(target, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
    gl::TexParameteri(target, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::REPEAT));
    gl::TexParameteri(target, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::REPEAT));
    gl::GenerateMipmap(target);
}

} // namespace

LotTerrainRenderer::~LotTerrainRenderer()
{
    clear();
    if (m_ground_program) gl::DeleteProgram(m_ground_program);
    if (m_water_program) gl::DeleteProgram(m_water_program);
}

bool LotTerrainRenderer::init(std::string& error)
{
    const std::string ground_fs = with_scene_light(kGroundFS);
    m_ground_program = compile_program(kGroundVS, ground_fs.c_str(), error);
    if (!m_ground_program) return false;
    m_water_program = compile_program(kWaterVS, kWaterFS, error);
    if (!m_water_program) return false;
    gl::UseProgram(m_ground_program);
    gl::Uniform1i(gl::GetUniformLocation(m_ground_program, "u_base"), 0);
    gl::Uniform1i(gl::GetUniformLocation(m_ground_program, "u_paints"), 1);
    gl::Uniform1i(gl::GetUniformLocation(m_ground_program, "u_masks"), 2);
    return true;
}

void LotTerrainRenderer::upload(Mesh& mesh, const std::vector<float>& vertices, const std::vector<uint32_t>& indices)
{
    release(mesh);
    if (vertices.empty() || indices.empty()) return;
    gl::GenVertexArrays(1, &mesh.vao);
    gl::GenBuffers(1, &mesh.vbo);
    gl::GenBuffers(1, &mesh.ibo);
    gl::BindVertexArray(mesh.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, mesh.vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data(), gl::STATIC_DRAW);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, mesh.ibo);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(uint32_t)), indices.data(), gl::STATIC_DRAW);
    constexpr GLsizei stride = 6 * sizeof(float);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, stride, nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 3, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);
    mesh.count = static_cast<int>(indices.size());
}

void LotTerrainRenderer::release(Mesh& mesh)
{
    if (mesh.vbo) gl::DeleteBuffers(1, &mesh.vbo);
    if (mesh.ibo) gl::DeleteBuffers(1, &mesh.ibo);
    if (mesh.vao) gl::DeleteVertexArrays(1, &mesh.vao);
    mesh = {};
}

void LotTerrainRenderer::clear()
{
    release(m_ground);
    release(m_water);
    for (unsigned* t : {&m_base, &m_paints, &m_masks}) {
        if (*t) gl::DeleteTextures(1, t);
        *t = 0;
    }
    m_paint_count = 0;
}

void LotTerrainRenderer::set_ground(const std::vector<float>& vertices, const std::vector<uint32_t>& indices, const Image& base,
    const std::vector<Image>& paints, int mask_width, int mask_height, const std::vector<std::vector<uint8_t>>& masks)
{
    release(m_ground);
    for (unsigned* t : {&m_base, &m_paints, &m_masks}) {
        if (*t) gl::DeleteTextures(1, t);
        *t = 0;
    }
    upload(m_ground, vertices, indices);
    gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);

    const Image fallback{1, 1, {110, 140, 70, 255}};
    const Image& b = base.width > 0 && base.rgba.size() >= static_cast<size_t>(base.width) * base.height * 4 ? base : fallback;
    gl::GenTextures(1, &m_base);
    gl::BindTexture(gl::TEXTURE_2D, m_base);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), b.width, b.height, 0, gl::RGBA, gl::UNSIGNED_BYTE, b.rgba.data());
    repeat_mipmapped(gl::TEXTURE_2D);

    const size_t count = std::min(paints.size(), masks.size());
    m_paint_count = static_cast<int>(count);
    if (count == 0 || mask_width <= 0 || mask_height <= 0) {
        m_paint_count = 0;
        return;
    }
    int w = 32, h = 32;
    for (size_t i = 0; i < count; ++i) {
        w = std::max(w, paints[i].width);
        h = std::max(h, paints[i].height);
    }
    w = std::min(w, 1024);
    h = std::min(h, 1024);
    gl::GenTextures(1, &m_paints);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, m_paints);
    gl::TexImage3D(gl::TEXTURE_2D_ARRAY, 0, static_cast<GLint>(gl::RGBA8), w, h, static_cast<GLsizei>(count), 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
    for (size_t i = 0; i < count; ++i) {
        const std::vector<uint8_t> px = resized(paints[i], w, h);
        gl::TexSubImage3D(gl::TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(i), w, h, 1, gl::RGBA, gl::UNSIGNED_BYTE, px.data());
    }
    repeat_mipmapped(gl::TEXTURE_2D_ARRAY);

    gl::GenTextures(1, &m_masks);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, m_masks);
    gl::TexImage3D(gl::TEXTURE_2D_ARRAY, 0, static_cast<GLint>(gl::R8), mask_width, mask_height, static_cast<GLsizei>(count), 0, gl::RED,
        gl::UNSIGNED_BYTE, nullptr);
    const size_t mask_size = static_cast<size_t>(mask_width) * mask_height;
    for (size_t i = 0; i < count; ++i) {
        if (masks[i].size() < mask_size) continue;
        gl::TexSubImage3D(gl::TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(i), mask_width, mask_height, 1, gl::RED, gl::UNSIGNED_BYTE,
            masks[i].data());
    }
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
    m_mask_size[0] = static_cast<float>(mask_width);
    m_mask_size[1] = static_cast<float>(mask_height);
}

bool LotTerrainRenderer::update_masks(int mask_width, int mask_height, const std::vector<std::vector<uint8_t>>& masks)
{
    const size_t mask_size = static_cast<size_t>(mask_width) * static_cast<size_t>(mask_height);
    if (!m_masks || m_paint_count <= 0 || masks.size() != static_cast<size_t>(m_paint_count) || static_cast<float>(mask_width) != m_mask_size[0] ||
        static_cast<float>(mask_height) != m_mask_size[1]) {
        return false;
    }
    for (const auto& m : masks) {
        if (m.size() < mask_size) return false;
    }
    gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, m_masks);
    for (size_t i = 0; i < masks.size(); ++i) {
        gl::TexSubImage3D(gl::TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(i), mask_width, mask_height, 1, gl::RED, gl::UNSIGNED_BYTE,
            masks[i].data());
    }
    return true;
}

void LotTerrainRenderer::set_water(const std::vector<float>& vertices, const std::vector<uint32_t>& indices)
{
    upload(m_water, vertices, indices);
}

void LotTerrainRenderer::draw_ground(const Mat4& view_proj, const Mat4& world, const Lighting& lighting,
    const std::vector<PointLight>& lamps)
{
    if (!m_ground.count) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::CULL_FACE);
    gl::UseProgram(m_ground_program);
    gl::UniformMatrix4fv(gl::GetUniformLocation(m_ground_program, "u_vp"), 1, gl::FALSE_, view_proj.m);
    gl::UniformMatrix4fv(gl::GetUniformLocation(m_ground_program, "u_world"), 1, gl::FALSE_, world.m);
    float eye[4];
    eye_of(view_proj, eye);
    set_light_uniforms(m_ground_program, lighting, eye);
    gl::Uniform1f(gl::GetUniformLocation(m_ground_program, "u_night"), lighting.night);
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
        gl::Uniform4fv(gl::GetUniformLocation(m_ground_program, "u_points"), count, points);
    }
    gl::Uniform1i(gl::GetUniformLocation(m_ground_program, "u_point_count"), count);
    gl::Uniform1i(gl::GetUniformLocation(m_ground_program, "u_count"), m_paint_count);
    gl::Uniform2f(gl::GetUniformLocation(m_ground_program, "u_mask_size"), m_mask_size[0], m_mask_size[1]);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, m_base);
    gl::ActiveTexture(gl::TEXTURE0 + 1);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, m_paints);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, m_masks);
    // Over the neighborhood's terrain, which runs under the lot.
    gl::Enable(gl::POLYGON_OFFSET_FILL);
    gl::PolygonOffset(-1.0f, -4.0f);
    gl::BindVertexArray(m_ground.vao);
    gl::DrawElements(gl::TRIANGLES, m_ground.count, gl::UNSIGNED_INT, nullptr);
    gl::Disable(gl::POLYGON_OFFSET_FILL);
    gl::BindVertexArray(0);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, 0);
    gl::ActiveTexture(gl::TEXTURE0 + 1);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, 0);
    gl::ActiveTexture(gl::TEXTURE0);
}

void LotTerrainRenderer::draw_water(const Mat4& view_proj, const Mat4& world, const Vec3& eye, const Lighting& lighting, float time)
{
    if (!m_water.count) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::Enable(gl::BLEND);
    gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    gl::Disable(gl::CULL_FACE);
    gl::UseProgram(m_water_program);
    gl::UniformMatrix4fv(gl::GetUniformLocation(m_water_program, "u_vp"), 1, gl::FALSE_, view_proj.m);
    gl::UniformMatrix4fv(gl::GetUniformLocation(m_water_program, "u_world"), 1, gl::FALSE_, world.m);
    gl::Uniform3f(gl::GetUniformLocation(m_water_program, "u_eye"), eye.x, eye.y, eye.z);
    const Vec3& light = lighting.direction;
    gl::Uniform3f(gl::GetUniformLocation(m_water_program, "u_light"), light.x, light.y, light.z);
    gl::Uniform3f(gl::GetUniformLocation(m_water_program, "u_sky"), lighting.sky.x, lighting.sky.y, lighting.sky.z);
    gl::Uniform1f(gl::GetUniformLocation(m_water_program, "u_bright"), brightness(lighting));
    gl::Uniform1f(gl::GetUniformLocation(m_water_program, "u_sun_amount"), std::min(1.0f, (lighting.sun.x + lighting.sun.y + lighting.sun.z) / 1.95f));
    gl::Uniform1f(gl::GetUniformLocation(m_water_program, "u_time"), time);
    gl::BindVertexArray(m_water.vao);
    gl::DrawElements(gl::TRIANGLES, m_water.count, gl::UNSIGNED_INT, nullptr);
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

} // namespace genie::gfx
