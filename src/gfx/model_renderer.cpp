#include "gfx/model_renderer.h"

#include "gfx/gl.h"
#include "gfx/renderer2d.h"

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
void main() {
    v_normal = mat3(u_world) * a_normal;
    v_uv = a_uv;
    gl_Position = u_vp * u_world * vec4(a_pos, 1.0);
}
)";

// Two-sided diffuse lighting (meshes are drawn without face culling). Unlit
// materials, such as the soft shadows under trees, keep their flat color.
const char* kModelFS = R"(#version 450 core
in vec3 v_normal;
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec3 u_light;
uniform float u_alpha_ref;
uniform float u_textured;
uniform vec3 u_diffuse;
uniform float u_alpha_mul;
uniform float u_lit;
uniform float u_highlight;
out vec4 o_color;
void main() {
    vec4 c = u_textured > 0.5 ? texture(u_tex, v_uv) : vec4(0.75, 0.75, 0.75, 1.0);
    if (c.a < u_alpha_ref) discard;
    c.rgb *= u_diffuse;
    c.a *= u_alpha_mul;
    if (u_lit > 0.5) {
        vec3 n = normalize(v_normal);
        float diffuse = abs(dot(n, normalize(u_light)));
        c.rgb *= 0.45 + 0.65 * diffuse;
    }
    c.rgb = mix(c.rgb, vec3(1.0, 0.95, 0.55), u_highlight * 0.45);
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
    m_program = compile_program(kModelVS, kModelFS, error);
    if (!m_program) return false;
    m_u_vp = gl::GetUniformLocation(m_program, "u_vp");
    m_u_world = gl::GetUniformLocation(m_program, "u_world");
    m_u_light = gl::GetUniformLocation(m_program, "u_light");
    m_u_alpha_ref = gl::GetUniformLocation(m_program, "u_alpha_ref");
    m_u_textured = gl::GetUniformLocation(m_program, "u_textured");
    m_u_diffuse = gl::GetUniformLocation(m_program, "u_diffuse");
    m_u_alpha_mul = gl::GetUniformLocation(m_program, "u_alpha_mul");
    m_u_lit = gl::GetUniformLocation(m_program, "u_lit");
    m_u_highlight = gl::GetUniformLocation(m_program, "u_highlight");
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

unsigned ModelRenderer::texture(const std::string& name, const DbpfPackage* local, bool clamp)
{
    const std::string id = name + (clamp ? "#clamp" : "") + (local ? "@" + local->path().generic_string() : std::string{});
    if (auto it = m_textures.find(id); it != m_textures.end()) return it->second;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    unsigned tex = 0;
    if (m_loader && m_loader(name, local, rgba, w, h) && w > 0 && h > 0) {
        gl::GenTextures(1, &tex);
        gl::BindTexture(gl::TEXTURE_2D, tex);
        gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), w, h, 0, gl::RGBA, gl::UNSIGNED_BYTE, rgba.data());
        gl::GenerateMipmap(gl::TEXTURE_2D);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR_MIPMAP_LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
        const GLint wrap = static_cast<GLint>(clamp ? gl::CLAMP_TO_EDGE : gl::REPEAT);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, wrap);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, wrap);
    } else {
        ++m_missing_textures;
    }
    m_textures[id] = tex;
    return tex;
}

int ModelRenderer::add(const Model& model, bool clamp)
{
    Gpu gpu;
    for (const ModelMesh& mesh : model.meshes) {
        if (mesh.indices.empty() || mesh.vertices.empty()) continue;
        Part p;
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
        p.texture = mesh.material.texture.empty() ? 0 : texture(mesh.material.texture, mesh.material.local, clamp);
        p.alpha_test = mesh.material.alpha_test;
        p.alpha_ref = mesh.material.alpha_ref;
        p.blend = mesh.material.blend;
        p.lighting = mesh.material.lighting;
        for (int i = 0; i < 3; ++i) p.diffuse[i] = mesh.material.diffuse[i];
        p.alpha_multiplier = mesh.material.alpha_multiplier;
        p.depth_bias = mesh.material.depth_bias;
        p.cull = mesh.material.cull_back_faces;
        gpu.parts.push_back(p);
    }
    m_models.push_back(std::move(gpu));
    return static_cast<int>(m_models.size()) - 1;
}

void ModelRenderer::draw_parts(const std::vector<ModelInstance>& instances, bool blended)
{
    for (const ModelInstance& inst : instances) {
        if (!inst.visible || inst.model < 0 || static_cast<size_t>(inst.model) >= m_models.size()) continue;
        bool world_set = false;
        for (const Part& p : m_models[static_cast<size_t>(inst.model)].parts) {
            const bool is_blended = p.blend != ModelMaterial::Blend::None;
            if (is_blended != blended) continue;
            if (inst.ground_only && !p.depth_bias) continue;
            if (!world_set) {
                gl::UniformMatrix4fv(m_u_world, 1, gl::FALSE_, inst.world.m);
                gl::Uniform1f(m_u_highlight, inst.highlight);
                world_set = true;
            }
            if (blended) {
                switch (p.blend) {
                case ModelMaterial::Blend::Additive: gl::BlendFunc(gl::SRC_ALPHA, gl::ONE); break;
                case ModelMaterial::Blend::Premultiplied: gl::BlendFunc(gl::ONE, gl::ONE_MINUS_SRC_ALPHA); break;
                default: gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA); break;
                }
            }
            gl::Uniform1f(m_u_alpha_ref, p.alpha_test ? p.alpha_ref : (blended ? 0.01f : -1.0f));
            gl::Uniform1f(m_u_textured, p.texture ? 1.0f : 0.0f);
            gl::Uniform3f(m_u_diffuse, p.diffuse[0], p.diffuse[1], p.diffuse[2]);
            gl::Uniform1f(m_u_alpha_mul, p.alpha_multiplier);
            gl::Uniform1f(m_u_lit, p.lighting ? 1.0f : 0.0f);
            gl::BindTexture(gl::TEXTURE_2D, p.texture);
            if (p.cull) {
                gl::Enable(gl::CULL_FACE);
                gl::CullFace(gl::BACK);
            }
            if (p.depth_bias) {
                gl::Enable(gl::POLYGON_OFFSET_FILL);
                gl::PolygonOffset(-1.0f * static_cast<float>(p.depth_bias), -4.0f * static_cast<float>(p.depth_bias));
            }
            gl::BindVertexArray(p.vao);
            gl::DrawElements(gl::TRIANGLES, p.index_count, gl::UNSIGNED_INT, nullptr);
            if (p.depth_bias) gl::Disable(gl::POLYGON_OFFSET_FILL);
            if (p.cull) gl::Disable(gl::CULL_FACE);
        }
    }
}

void ModelRenderer::draw(const Mat4& view_proj, const std::vector<ModelInstance>& instances, const Vec3& light)
{
    if (instances.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::Disable(gl::CULL_FACE);
    gl::UseProgram(m_program);
    gl::UniformMatrix4fv(m_u_vp, 1, gl::FALSE_, view_proj.m);
    gl::Uniform3f(m_u_light, light.x, light.y, light.z);
    gl::ActiveTexture(gl::TEXTURE0);

    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
    draw_parts(instances, false);

    gl::Enable(gl::BLEND);
    gl::DepthMask(gl::FALSE_);
    draw_parts(instances, true);

    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(0);
}

} // namespace genie::gfx
