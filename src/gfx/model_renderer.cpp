#include "gfx/model_renderer.h"

#include "gfx/gl.h"
#include "gfx/renderer2d.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <map>
#include <tuple>
#include <unordered_map>

namespace genie::gfx {
namespace {

const char* kModelVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
uniform mat4 u_vp;
uniform mat4 u_world;
out vec3 v_normal;
out vec2 v_uv;
out vec3 v_world;
void main() {
    v_normal = mat3(u_world) * a_normal;
    v_uv = a_uv;
    vec4 world = u_world * vec4(a_pos, 1.0);
    v_world = world.xyz;
    gl_Position = u_vp * world;
}
)";

// Diffuse lighting from the sun or moon and the game's other lights (see
// gfx/lighting.h; some meshes show both faces) and, at night, from
// lamps nearby. Unlit materials, such as
// the soft shadows under trees, keep their flat color, dimmed at night.
// Depth pull for shadow parts whose material names none (see draw_parts).
constexpr int kShadowDepthBias = 3;

const char* kModelFS = R"(#version 450 core
in vec3 v_normal;
in vec2 v_uv;
in vec3 v_world;
uniform sampler2D u_tex;
uniform float u_unlit;
uniform float u_sim;
uniform float u_night;
uniform float u_night_only;
uniform vec4 u_points[32];
uniform int u_point_count;
uniform float u_glow;
uniform float u_alpha_ref;
uniform float u_textured;
uniform vec3 u_diffuse;
uniform float u_alpha_mul;
uniform float u_lit;
uniform float u_highlight;
uniform float u_premul;
// u_eye (vec4) comes from the shared scene-light block (gfx/lighting.cpp).
uniform float u_one_sided;
out vec4 o_color;
void main() {
    // One layer of a two-layer sheet: only from the side it faces.
    // (The triangle's own plane, turned to the camera, says which way it
    // faces: the interpolated normal alone tips over at curved edges.)
    vec3 face = cross(dFdx(v_world), dFdy(v_world));
    if (dot(face, u_eye.xyz - v_world * u_eye.w) < 0.0) face = -face;
    // A Sim's clothes are skinned, and where they stretch (a long skirt
    // pulled between the legs as she walks) the corners' normals can turn
    // away from the triangle they sit on: by normals alone those fragments
    // were cut out and the world showed through. The triangle's winding
    // still says which way it faces: front faces are wound counter-clockwise
    // in the game's Z-up space, which game_to_view's swap of Y and Z (a
    // reflection) shows clockwise. So a Sim's fragment stays when either
    // says it faces the camera.
    const bool wound_to_camera = u_sim > 0.5 && !gl_FrontFacing;
    if (u_one_sided > 0.5 && dot(v_normal, face) < 0.0 && !wound_to_camera) discard;
    // u_textured: 1 = texture, 2 = untextured with the vertex alpha in the first UV.
    vec4 c = u_textured > 1.5 ? vec4(0.75, 0.75, 0.75, v_uv.x) : u_textured > 0.5 ? texture(u_tex, v_uv) : vec4(0.75, 0.75, 0.75, 1.0);
    if (c.a < u_alpha_ref) discard;
    c.a *= u_alpha_mul;
    if (u_night_only > 0.5) c.a *= u_night;
    if (u_lit > 0.5) {
        vec3 n = normalize(v_normal);
        vec3 light = scene_light(n, v_world, u_sim);
        for (int i = 0; i < u_point_count; ++i) {
            vec3 d = u_points[i].xyz - v_world;
            float fall = clamp(1.0 - length(d) / u_points[i].w, 0.0, 1.0);
            light += vec3(1.0, 0.82, 0.58) * (0.9 * u_night * fall * fall);
        }
        // Self-lit models keep facets from a fixed light above, brighter than noon.
        vec3 own = vec3(0.7 + 0.7 * abs(dot(n, normalize(vec3(0.3, 0.9, 0.4)))));
        c.rgb *= lit_factor(mix(light, own, min(u_glow, 1.0)), u_diffuse);
        // Past 1 it gives off light of its own: brighter than anything lit,
        // its colour pushed toward full strength (the neighborhood's plumbobs).
        if (u_glow > 1.0) {
            c.rgb = min(c.rgb * u_glow + (u_glow - 1.0) * 0.12 * normalize(c.rgb + 1e-4), vec3(1.0));
            // Glass: sharp glints of the sun (and of a fixed light from the
            // other side, so one shows whichever way it faces) off its flat
            // facets as it turns, and a pale sheen along its edges.
            vec3 v = normalize(u_eye.xyz - v_world * u_eye.w);
            vec3 nf = dot(n, v) < 0.0 ? -n : n;
            float spec = pow(max(dot(nf, normalize(normalize(u_light) + v)), 0.0), 60.0);
            spec += 0.6 * pow(max(dot(nf, normalize(normalize(vec3(-0.4, 0.8, -0.3)) + v)), 0.0), 40.0);
            float rim = pow(1.0 - max(dot(nf, v), 0.0), 3.0);
            c.rgb = min(c.rgb + (u_sun + 0.6) * spec + vec3(0.55, 0.75, 0.65) * (0.6 * rim), vec3(1.0));
        }
    } else {
        c.rgb *= u_diffuse;
        if (u_night_only < 0.5) c.rgb *= u_unlit;
    }
    // Pre-multiplied colours are tinted by their own coverage.
    // A negative highlight tints red (Buy mode's object that can't go there).
    vec3 hc = u_highlight < 0.0 ? vec3(1.0, 0.15, 0.1) : vec3(1.0, 0.95, 0.55);
    c.rgb = mix(c.rgb, hc * (u_premul > 0.5 ? c.a : 1.0), abs(u_highlight) * 0.45);
    o_color = c;
}
)";

} // namespace

ModelRenderer::~ModelRenderer()
{
    clear();
    if (m_program) gl::DeleteProgram(m_program);
}

bool ModelRenderer::init(std::string& error)
{
    const std::string fs = with_scene_light(kModelFS);
    m_program = compile_program(kModelVS, fs.c_str(), error);
    if (!m_program) return false;
    m_u_vp = gl::GetUniformLocation(m_program, "u_vp");
    m_u_world = gl::GetUniformLocation(m_program, "u_world");
    m_u_sim = gl::GetUniformLocation(m_program, "u_sim");
    m_u_unlit = gl::GetUniformLocation(m_program, "u_unlit");
    m_u_night = gl::GetUniformLocation(m_program, "u_night");
    m_u_night_only = gl::GetUniformLocation(m_program, "u_night_only");
    m_u_points = gl::GetUniformLocation(m_program, "u_points");
    m_u_point_count = gl::GetUniformLocation(m_program, "u_point_count");
    m_u_glow = gl::GetUniformLocation(m_program, "u_glow");
    m_u_alpha_ref = gl::GetUniformLocation(m_program, "u_alpha_ref");
    m_u_textured = gl::GetUniformLocation(m_program, "u_textured");
    m_u_diffuse = gl::GetUniformLocation(m_program, "u_diffuse");
    m_u_alpha_mul = gl::GetUniformLocation(m_program, "u_alpha_mul");
    m_u_lit = gl::GetUniformLocation(m_program, "u_lit");
    m_u_highlight = gl::GetUniformLocation(m_program, "u_highlight");
    m_u_premul = gl::GetUniformLocation(m_program, "u_premul");
    m_u_eye = gl::GetUniformLocation(m_program, "u_eye");
    m_u_one_sided = gl::GetUniformLocation(m_program, "u_one_sided");
    gl::UseProgram(m_program);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_tex"), 0);
    return true;
}

void ModelRenderer::clear()
{
    for (auto& m : m_models) {
        for (auto& p : m.parts) {
            gl::DeleteBuffers(1, &p.vbo);
            gl::DeleteBuffers(1, &p.ibo);
            gl::DeleteVertexArrays(1, &p.vao);
        }
    }
    m_models.clear();
    for (auto& [name, tex] : m_textures) {
        if (tex) gl::DeleteTextures(1, &tex);
    }
    m_textures.clear();
    m_missing_textures = 0;
}

void ModelRenderer::remove(int model)
{
    if (model < 0 || static_cast<size_t>(model) >= m_models.size()) return;
    for (auto& p : m_models[static_cast<size_t>(model)].parts) {
        gl::DeleteBuffers(1, &p.vbo);
        gl::DeleteBuffers(1, &p.ibo);
        gl::DeleteVertexArrays(1, &p.vao);
    }
    m_models[static_cast<size_t>(model)].parts.clear();
}

void ModelRenderer::update_vertices(int model, size_t mesh, const std::vector<float>& vertices)
{
    if (model < 0 || static_cast<size_t>(model) >= m_models.size()) return;
    for (const Part& p : m_models[static_cast<size_t>(model)].parts) {
        if (p.mesh != mesh || p.vertex_floats != vertices.size()) continue;
        gl::BindBuffer(gl::ARRAY_BUFFER, p.vbo);
        gl::BufferSubData(gl::ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data());
        gl::BindBuffer(gl::ARRAY_BUFFER, 0);
        // A moving limb or door can leave the box the model started in.
        grow_bounds(m_models[static_cast<size_t>(model)], vertices);
        return;
    }
}

namespace {
// Whether a placement turns its model inside out: triangles then show wound
// the other way round.
bool reflects(const Mat4& world)
{
    const float* m = world.m;
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]) < 0;
}
} // namespace

int ModelRenderer::add_merged(const std::vector<ModelInstance>& instances, const std::function<void()>& busy)
{
    // Parts are grouped by everything draw_parts sets for them.
    using Key = std::tuple<unsigned, bool, float, int, bool, float, float, float, float, bool, int, bool, bool, bool, bool, bool>;
    struct Group {
        Part material;
        std::vector<float> vertices;
        std::vector<uint32_t> indices;
    };
    std::map<Key, Group> groups;
    // Each model's geometry is read back from its buffers once.
    struct Geometry {
        std::vector<float> vertices;
        std::vector<uint32_t> indices;
    };
    std::unordered_map<uint64_t, Geometry> read;
    for (const ModelInstance& inst : instances) {
        if (busy) busy();
        if (!inst.visible || inst.model < 0 || static_cast<size_t>(inst.model) >= m_models.size()) continue;
        const Gpu& gpu = m_models[static_cast<size_t>(inst.model)];
        for (size_t pi = 0; pi < gpu.parts.size(); ++pi) {
            const Part& p = gpu.parts[pi];
            if (inst.ground_only && !p.depth_bias) continue;
            const uint64_t id = (static_cast<uint64_t>(inst.model) << 32) | pi;
            auto it = read.find(id);
            if (it == read.end()) {
                Geometry g;
                g.vertices.resize(p.vertex_floats);
                g.indices.resize(static_cast<size_t>(p.index_count));
                // Read through the copy target, which no vertex array holds on to.
                gl::BindBuffer(gl::COPY_READ_BUFFER, p.vbo);
                gl::GetBufferSubData(gl::COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(g.vertices.size() * sizeof(float)), g.vertices.data());
                gl::BindBuffer(gl::COPY_READ_BUFFER, p.ibo);
                gl::GetBufferSubData(gl::COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(g.indices.size() * sizeof(uint32_t)), g.indices.data());
                gl::BindBuffer(gl::COPY_READ_BUFFER, 0);
                it = read.emplace(id, std::move(g)).first;
            }
            const Geometry& g = it->second;
            const Key key{p.texture, p.alpha_test, p.alpha_ref, static_cast<int>(p.blend), p.lighting, p.diffuse[0], p.diffuse[1],
                p.diffuse[2], p.alpha_multiplier, p.vertex_alpha, p.depth_bias, p.cull, p.blend_with_opaque, p.night_only, p.shadow, p.one_sided};
            Group& group = groups[key];
            if (group.vertices.empty()) group.material = p;
            const uint32_t base = static_cast<uint32_t>(group.vertices.size() / 8);
            const float* w = inst.world.m;
            for (size_t v = 0; v + 7 < g.vertices.size(); v += 8) {
                const float* s = &g.vertices[v];
                // Positions by the whole matrix, normals by its 3x3 part, as the vertex shader does.
                group.vertices.push_back(w[0] * s[0] + w[4] * s[1] + w[8] * s[2] + w[12]);
                group.vertices.push_back(w[1] * s[0] + w[5] * s[1] + w[9] * s[2] + w[13]);
                group.vertices.push_back(w[2] * s[0] + w[6] * s[1] + w[10] * s[2] + w[14]);
                group.vertices.push_back(w[0] * s[3] + w[4] * s[4] + w[8] * s[5]);
                group.vertices.push_back(w[1] * s[3] + w[5] * s[4] + w[9] * s[5]);
                group.vertices.push_back(w[2] * s[3] + w[6] * s[4] + w[10] * s[5]);
                group.vertices.push_back(s[6]);
                group.vertices.push_back(s[7]);
            }
            // Wound the game's way still, once a reflection moved the corners.
            const bool reflected = reflects(inst.world);
            for (size_t i = 0; i + 2 < g.indices.size(); i += 3) {
                group.indices.push_back(base + g.indices[i]);
                group.indices.push_back(base + g.indices[i + (reflected ? 2 : 1)]);
                group.indices.push_back(base + g.indices[i + (reflected ? 1 : 2)]);
            }
        }
    }
    if (groups.empty()) return -1;

    Gpu gpu;
    for (auto& [key, group] : groups) {
        if (group.indices.empty()) continue;
        Part p = group.material;
        p.mesh = 0;
        p.vertex_floats = group.vertices.size();
        p.index_count = static_cast<int>(group.indices.size());
        gl::GenVertexArrays(1, &p.vao);
        gl::GenBuffers(1, &p.vbo);
        gl::GenBuffers(1, &p.ibo);
        gl::BindVertexArray(p.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, p.vbo);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(group.vertices.size() * sizeof(float)), group.vertices.data(), gl::STATIC_DRAW);
        gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, p.ibo);
        gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(group.indices.size() * sizeof(uint32_t)), group.indices.data(), gl::STATIC_DRAW);
        constexpr GLsizei stride = 8 * sizeof(float);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, stride, nullptr);
        gl::EnableVertexAttribArray(1);
        gl::VertexAttribPointer(1, 3, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(3 * sizeof(float)));
        gl::EnableVertexAttribArray(2);
        gl::VertexAttribPointer(2, 2, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(6 * sizeof(float)));
        gl::BindVertexArray(0);
        const bool blended = p.blend != ModelMaterial::Blend::None && !p.blend_with_opaque;
        (blended ? gpu.has_blended : gpu.has_opaque) = true;
        grow_bounds(gpu, group.vertices);
        gpu.parts.push_back(p);
    }
    m_models.push_back(std::move(gpu));
    return static_cast<int>(m_models.size()) - 1;
}

void ModelRenderer::grow_bounds(Gpu& gpu, const std::vector<float>& vertices)
{
    float* b = gpu.bounds;
    for (size_t i = 0; i + 2 < vertices.size(); i += 8) {
        const float* v = &vertices[i];
        if (!gpu.has_bounds) {
            b[0] = b[3] = v[0];
            b[1] = b[4] = v[1];
            b[2] = b[5] = v[2];
            gpu.has_bounds = true;
            continue;
        }
        for (int a = 0; a < 3; ++a) {
            b[a] = std::min(b[a], v[a]);
            b[a + 3] = std::max(b[a + 3], v[a]);
        }
    }
}

bool ModelRenderer::box_on_screen(const Mat4& m, const float b[6])
{
    // The box's eight corners in clip space. It is off screen when all of
    // them are beyond the same side of the view (each side is a plane in
    // clip space, so this holds even for corners behind the camera).
    unsigned all_out = 0x3F;
    for (int c = 0; c < 8; ++c) {
        const float x = b[(c & 1) ? 3 : 0], y = b[(c & 2) ? 4 : 1], z = b[(c & 4) ? 5 : 2];
        const float cx = m.m[0] * x + m.m[4] * y + m.m[8] * z + m.m[12];
        const float cy = m.m[1] * x + m.m[5] * y + m.m[9] * z + m.m[13];
        const float cz = m.m[2] * x + m.m[6] * y + m.m[10] * z + m.m[14];
        const float cw = m.m[3] * x + m.m[7] * y + m.m[11] * z + m.m[15];
        unsigned out = 0;
        if (cx < -cw) out |= 1;
        if (cx > cw) out |= 2;
        if (cy < -cw) out |= 4;
        if (cy > cw) out |= 8;
        if (cz < -cw) out |= 16;
        if (cz > cw) out |= 32;
        all_out &= out;
        if (!all_out) return true;
    }
    return false;
}

unsigned ModelRenderer::texture(const std::string& name, const DbpfPackage* local, bool clamp, ModelMaterial::Filter filter,
    const ModelImage* image)
{
    using Filter = ModelMaterial::Filter;
    const std::string id = name + (clamp ? "#clamp" : "") +
                           (filter == Filter::Point ? "#point" : filter == Filter::Bilinear ? "#bilinear" : "") + (local ? "@" + local->path().generic_string() : std::string{});
    if (auto it = m_textures.find(id); it != m_textures.end()) return it->second;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    unsigned tex = 0;
    const bool have = image ? (w = image->width, h = image->height, image->rgba.size() >= static_cast<size_t>(w) * h * 4)
                            : (m_loader && m_loader(name, local, rgba, w, h));
    if (have && w > 0 && h > 0) {
        const uint8_t* pixels = image ? image->rgba.data() : rgba.data();
        gl::GenTextures(1, &tex);
        gl::BindTexture(gl::TEXTURE_2D, tex);
        gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), w, h, 0, gl::RGBA, gl::UNSIGNED_BYTE, pixels);
        // Lot imposters are sampled from their one rendered size, as in the
        // game: mipmaps would blur their small atlases and bleed neighbouring
        // pieces into each other.
        GLenum min_filter = gl::LINEAR_MIPMAP_LINEAR, mag_filter = gl::LINEAR;
        if (filter == Filter::Mipmapped) {
            gl::GenerateMipmap(gl::TEXTURE_2D);
        } else {
            min_filter = mag_filter = filter == Filter::Point ? gl::NEAREST : gl::LINEAR;
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAX_LEVEL, 0);
        }
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(min_filter));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(mag_filter));
        const GLint wrap = static_cast<GLint>(clamp ? gl::CLAMP_TO_EDGE : gl::REPEAT);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, wrap);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, wrap);
    } else {
        ++m_missing_textures;
    }
    m_textures[id] = tex;
    return tex;
}

namespace {

// Whether a mesh is a sheet with a front and a back, such as a poster: the
// same corners twice with opposite vertex normals. Drawn from both sides its
// two layers fight each other for depth.
bool has_back_to_back_layers(const ModelMesh& mesh)
{
    // Corner by corner, not triangle by triangle: the two layers share their
    // corners but may split them into triangles differently.
    const auto& v = mesh.vertices;
    const size_t count = v.size() / 8;
    std::vector<bool> used(count, false);
    for (uint32_t i : mesh.indices) {
        if (i < count) used[i] = true;
    }
    auto q = [](float f) { return static_cast<int64_t>(std::lround(f * 1000.0f)); };
    std::map<std::array<int64_t, 3>, std::array<float, 3>> normals; // by corner: the first normal seen there
    int shared = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!used[i]) continue;
        const float* p = &v[i * 8];
        const std::array<float, 3> n{p[3], p[4], p[5]};
        auto [it, added] = normals.emplace(std::array<int64_t, 3>{q(p[0]), q(p[1]), q(p[2])}, n);
        if (added) continue;
        const auto& m = it->second;
        const float dot = m[0] * n[0] + m[1] * n[1] + m[2] * n[2];
        const float len = std::sqrt((m[0] * m[0] + m[1] * m[1] + m[2] * m[2]) * (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]));
        if (len > 0 && dot < -0.7f * len && ++shared >= 3) return true;
    }
    // Or the same triangle twice, facing opposite ways by its summed normals.
    using Corner = std::array<int64_t, 3>;
    std::map<std::array<Corner, 3>, std::array<float, 3>> triangles;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        std::array<Corner, 3> key{};
        std::array<float, 3> n{0, 0, 0};
        bool ok = true;
        for (size_t k = 0; k < 3; ++k) {
            const uint32_t i = mesh.indices[t + k];
            if (i >= count) { ok = false; break; }
            key[k] = {q(v[i * 8]), q(v[i * 8 + 1]), q(v[i * 8 + 2])};
            for (size_t a = 0; a < 3; ++a) n[a] += v[i * 8 + 3 + a];
        }
        if (!ok) continue;
        std::sort(key.begin(), key.end());
        auto [it, added] = triangles.emplace(key, n);
        if (!added && it->second[0] * n[0] + it->second[1] * n[1] + it->second[2] * n[2] < 0) return true;
    }
    return false;
}

} // namespace

int ModelRenderer::add(const Model& model, bool clamp)
{
    Gpu gpu;
    for (size_t m = 0; m < model.meshes.size(); ++m) {
        const ModelMesh& mesh = model.meshes[m];
        if (mesh.indices.empty() || mesh.vertices.empty() || !mesh.material.visible) continue;
        Part p;
        p.mesh = m;
        p.vertex_floats = mesh.vertices.size();
        gl::GenVertexArrays(1, &p.vao);
        gl::GenBuffers(1, &p.vbo);
        gl::GenBuffers(1, &p.ibo);
        gl::BindVertexArray(p.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, p.vbo);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(mesh.vertices.size() * sizeof(float)), mesh.vertices.data(), gl::STATIC_DRAW);
        gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, p.ibo);
        gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(mesh.indices.size() * sizeof(uint32_t)), mesh.indices.data(), gl::STATIC_DRAW);
        constexpr GLsizei stride = 8 * sizeof(float);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, stride, nullptr);
        gl::EnableVertexAttribArray(1);
        gl::VertexAttribPointer(1, 3, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(3 * sizeof(float)));
        gl::EnableVertexAttribArray(2);
        gl::VertexAttribPointer(2, 2, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(6 * sizeof(float)));
        gl::BindVertexArray(0);
        p.index_count = static_cast<int>(mesh.indices.size());
        p.texture = mesh.material.texture.empty() ? 0 : texture(mesh.material.texture, mesh.material.local,
                                                   clamp || mesh.material.clamp_uv, mesh.material.filter, mesh.material.image.get());
        p.alpha_test = mesh.material.alpha_test;
        p.alpha_ref = mesh.material.alpha_ref;
        p.blend = mesh.material.blend;
        p.lighting = mesh.material.lighting;
        for (int i = 0; i < 3; ++i) p.diffuse[i] = mesh.material.diffuse[i];
        p.alpha_multiplier = mesh.material.alpha_multiplier;
        p.vertex_alpha = mesh.material.vertex_alpha;
        p.depth_bias = mesh.material.depth_bias;
        p.cull = mesh.material.cull_back_faces;
        p.blend_with_opaque = mesh.material.blend_with_opaque && p.blend != ModelMaterial::Blend::None;
        p.night_only = mesh.material.night_only;
        p.one_sided = has_back_to_back_layers(mesh);
        {
            std::string part = mesh.part;
            for (char& c : part) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            p.shadow = part.find("shadow") != std::string::npos;
        }
        // Night glows add light whatever blend their material names.
        if (p.night_only) p.blend = ModelMaterial::Blend::Additive;
        p.textured = p.texture ? 1.0f : (p.vertex_alpha ? 2.0f : 0.0f);
        p.lit = p.lighting && !p.night_only ? 1.0f : 0.0f;
        p.premul = p.blend == ModelMaterial::Blend::Premultiplied ? 1.0f : 0.0f;
        const bool blended = p.blend != ModelMaterial::Blend::None && !p.blend_with_opaque;
        (blended ? gpu.has_blended : gpu.has_opaque) = true;
        grow_bounds(gpu, mesh.vertices);
        gpu.parts.push_back(p);
    }
    m_models.push_back(std::move(gpu));
    return static_cast<int>(m_models.size()) - 1;
}

void ModelRenderer::draw_parts(const std::vector<ModelInstance>& instances, bool blended, DrawState& st)
{
    // Only values that differ from what was last sent go to the driver: most
    // neighbouring parts share their material settings, and each GL call
    // costs CPU time in the driver.
    auto set1 = [](float& have, float want, int location) {
        if (have != want) {
            have = want;
            gl::Uniform1f(location, want);
        }
    };
    for (size_t k = 0; k < instances.size(); ++k) {
        // See-through parts write no depth, so they go back to front.
        const size_t i = blended ? m_order[k] : k;
        if (!m_shown[i]) continue;
        const ModelInstance& inst = instances[i];
        const Gpu& gpu = m_models[static_cast<size_t>(inst.model)];
        if (!(blended ? gpu.has_blended : gpu.has_opaque)) continue;
        bool world_set = false;
        // Which side to hide: on a lot, placed by game_to_view (a reflection:
        // it swaps Y and Z) and seen by a camera that reflects again, front
        // faces show counter-clockwise. A copy placed the other way round (a
        // mirrored one) shows them clockwise.
        const bool reflected = reflects(inst.world);
        for (const Part& p : gpu.parts) {
            const bool is_blended = p.blend != ModelMaterial::Blend::None && !p.blend_with_opaque;
            if (is_blended != blended) continue;
            if (inst.ground_only && !p.depth_bias) continue;
            if (p.night_only && m_night < 0.01f) continue;
            if (p.shadow && (!m_show_shadows || !inst.shadows)) continue;
            if (!world_set) {
                gl::UniformMatrix4fv(m_u_world, 1, gl::FALSE_, inst.world.m);
                set1(st.highlight, inst.highlight, m_u_highlight);
                set1(st.glow, inst.glow, m_u_glow);
                set1(st.sim, gpu.sim ? 1.0f : 0.0f, m_u_sim);
                world_set = true;
            }
            // In the opaque pass, blending is on only for parts blended with the opaque ones.
            if (!blended && st.blend_on != p.blend_with_opaque) {
                st.blend_on = p.blend_with_opaque;
                if (st.blend_on) gl::Enable(gl::BLEND);
                else gl::Disable(gl::BLEND);
            }
            if (blended || p.blend_with_opaque) {
                const int func = static_cast<int>(p.blend);
                if (st.blend_func != func) {
                    st.blend_func = func;
                    switch (p.blend) {
                    case ModelMaterial::Blend::Additive: gl::BlendFunc(gl::SRC_ALPHA, gl::ONE); break;
                    case ModelMaterial::Blend::Premultiplied: gl::BlendFunc(gl::ONE, gl::ONE_MINUS_SRC_ALPHA); break;
                    default: gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA); break;
                    }
                }
            }
            set1(st.alpha_ref, p.alpha_test ? p.alpha_ref : (blended ? 0.01f : -1.0f), m_u_alpha_ref);
            set1(st.textured, p.textured, m_u_textured);
            if (st.diffuse[0] != p.diffuse[0] || st.diffuse[1] != p.diffuse[1] || st.diffuse[2] != p.diffuse[2]) {
                for (int c = 0; c < 3; ++c) st.diffuse[c] = p.diffuse[c];
                gl::Uniform3f(m_u_diffuse, p.diffuse[0], p.diffuse[1], p.diffuse[2]);
            }
            set1(st.alpha_mul, p.alpha_multiplier, m_u_alpha_mul);
            set1(st.lit, p.lit, m_u_lit);
            set1(st.night_only, p.night_only ? 1.0f : 0.0f, m_u_night_only);
            set1(st.premul, p.premul, m_u_premul);
            set1(st.one_sided, p.one_sided ? 1.0f : 0.0f, m_u_one_sided);
            if (st.texture != p.texture) {
                st.texture = p.texture;
                gl::BindTexture(gl::TEXTURE_2D, p.texture);
            }
            const int cull = !p.cull ? 0 : reflected ? static_cast<int>(gl::BACK) : static_cast<int>(gl::FRONT);
            if (st.cull != cull) {
                st.cull = cull;
                if (cull) {
                    gl::Enable(gl::CULL_FACE);
                    gl::CullFace(static_cast<GLenum>(cull));
                } else {
                    gl::Disable(gl::CULL_FACE);
                }
            }
            // Drop shadows lie flat on the ground or a floor, and both of those
            // are pulled toward the camera (ground 1, floors 2), so a shadow
            // with no pull of its own z-fights them and flickers as the camera
            // moves. Shadows get a pull of 3, over the floors.
            const int bias = p.depth_bias ? p.depth_bias : (p.shadow ? kShadowDepthBias : 0);
            if (st.bias != bias) {
                if (!st.bias) gl::Enable(gl::POLYGON_OFFSET_FILL);
                if (bias) gl::PolygonOffset(-1.0f * static_cast<float>(bias), -4.0f * static_cast<float>(bias));
                else gl::Disable(gl::POLYGON_OFFSET_FILL);
                st.bias = bias;
            }
            if (st.vao != p.vao) {
                st.vao = p.vao;
                gl::BindVertexArray(p.vao);
            }
            gl::DrawElements(gl::TRIANGLES, p.index_count, gl::UNSIGNED_INT, nullptr);
            ++m_stats.draws;
        }
    }
}

void ModelRenderer::draw(const Mat4& view_proj, const std::vector<ModelInstance>& instances, const Lighting& lighting,
    const std::vector<PointLight>& lamps)
{
    if (instances.empty()) return;
    m_night = lighting.night;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::Disable(gl::CULL_FACE);
    gl::UseProgram(m_program);
    gl::UniformMatrix4fv(m_u_vp, 1, gl::FALSE_, view_proj.m);
    float eye[4];
    eye_of(view_proj, eye);
    set_light_uniforms(m_program, lighting, eye);
    // Unlit surfaces darken with the day.
    gl::Uniform1f(m_u_unlit, brightness(lighting));
    gl::Uniform1f(m_u_night, lighting.night);
    const int count = lighting.night > 0.01f ? static_cast<int>(std::min<size_t>(lamps.size(), kMaxLamps)) : 0;
    if (count > 0) {
        float points[kMaxLamps * 4];
        for (int i = 0; i < count; ++i) {
            points[i * 4 + 0] = lamps[static_cast<size_t>(i)].position.x;
            points[i * 4 + 1] = lamps[static_cast<size_t>(i)].position.y;
            points[i * 4 + 2] = lamps[static_cast<size_t>(i)].position.z;
            points[i * 4 + 3] = lamps[static_cast<size_t>(i)].radius;
        }
        gl::Uniform4fv(m_u_points, count, points);
    }
    gl::Uniform1i(m_u_point_count, count);
    gl::ActiveTexture(gl::TEXTURE0);

    // Copies outside the view are skipped in both passes.
    m_shown.assign(instances.size(), 0);
    for (size_t i = 0; i < instances.size(); ++i) {
        const ModelInstance& inst = instances[i];
        if (!inst.visible || inst.model < 0 || static_cast<size_t>(inst.model) >= m_models.size()) continue;
        const Gpu& gpu = m_models[static_cast<size_t>(inst.model)];
        if (gpu.parts.empty()) continue;
        ++m_stats.instances;
        if (!gpu.has_bounds || box_on_screen(view_proj * inst.world, gpu.bounds)) m_shown[i] = 1;
        else ++m_stats.culled;
    }

    DrawState state;
    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
    draw_parts(instances, false, state);

    gl::Enable(gl::BLEND);
    state.blend_on = true;
    gl::DepthMask(gl::FALSE_);
    {
        // By the distance of each copy's box centre (clip w grows away from
        // the camera), so glass in front of a railing is drawn after it.
        std::vector<float> depth(instances.size(), 0.0f);
        for (size_t i = 0; i < instances.size(); ++i) {
            if (!m_shown[i]) continue;
            const Gpu& gpu = m_models[static_cast<size_t>(instances[i].model)];
            const float* b = gpu.bounds;
            const float c[3] = {(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2};
            const Mat4 m = view_proj * instances[i].world;
            depth[i] = m.m[3] * c[0] + m.m[7] * c[1] + m.m[11] * c[2] + m.m[15];
        }
        m_order.resize(instances.size());
        for (size_t i = 0; i < m_order.size(); ++i) m_order[i] = i;
        std::stable_sort(m_order.begin(), m_order.end(), [&](size_t x, size_t y) { return depth[x] > depth[y]; });
    }
    draw_parts(instances, true, state);

    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    if (state.cull) gl::Disable(gl::CULL_FACE);
    if (state.bias) gl::Disable(gl::POLYGON_OFFSET_FILL);
    gl::BindVertexArray(0);
}

} // namespace genie::gfx
