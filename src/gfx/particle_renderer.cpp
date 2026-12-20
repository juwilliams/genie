#include "gfx/particle_renderer.h"

#include "gfx/gl.h"
#include "gfx/renderer2d.h"

namespace genie::gfx {
namespace {

constexpr GLenum kZero = 0;
constexpr GLenum kDstColor = 0x0306;

const char* kVS = R"(#version 450 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform mat4 u_clip;
out vec2 v_uv;
out vec4 v_color;
void main() {
    v_uv = a_uv;
    v_color = a_color;
    gl_Position = u_clip * vec4(a_pos, 1.0);
}
)";

const char* kFS = R"(#version 450 core
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
uniform float u_multiply;
out vec4 o_color;
void main() {
    vec4 c = texture(u_tex, v_uv) * v_color;
    // Multiplied: what's behind is darkened by the picture, as far as it shows.
    if (u_multiply > 0.5) c = vec4(mix(vec3(1.0), c.rgb, c.a), 1.0);
    o_color = c;
}
)";

constexpr size_t kFloats = 9; // per vertex

} // namespace

ParticleRenderer::~ParticleRenderer()
{
    if (m_program) gl::DeleteProgram(m_program);
    if (m_vbo) gl::DeleteBuffers(1, &m_vbo);
    if (m_vao) gl::DeleteVertexArrays(1, &m_vao);
    for (auto& [name, tex] : m_textures) {
        if (tex) gl::DeleteTextures(1, &tex);
    }
}

bool ParticleRenderer::init(std::string& error)
{
    if (m_program) return true;
    m_program = compile_program(kVS, kFS, error);
    if (!m_program) return false;
    m_u_clip = gl::GetUniformLocation(m_program, "u_clip");
    m_u_tex = gl::GetUniformLocation(m_program, "u_tex");
    m_u_multiply = gl::GetUniformLocation(m_program, "u_multiply");
    gl::GenVertexArrays(1, &m_vao);
    gl::GenBuffers(1, &m_vbo);
    gl::BindVertexArray(m_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_vbo);
    constexpr GLsizei stride = kFloats * sizeof(float);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, stride, nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 4, gl::FLOAT, gl::FALSE_, stride, reinterpret_cast<void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
    return true;
}

unsigned ParticleRenderer::texture(const std::string& name)
{
    if (auto it = m_textures.find(name); it != m_textures.end()) return it->second;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    unsigned tex = 0;
    if (m_loader && m_loader(name, rgba, w, h) && w > 0 && h > 0 && rgba.size() >= static_cast<size_t>(w) * h * 4) {
        gl::GenTextures(1, &tex);
        gl::BindTexture(gl::TEXTURE_2D, tex);
        gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), w, h, 0, gl::RGBA, gl::UNSIGNED_BYTE, rgba.data());
        gl::GenerateMipmap(gl::TEXTURE_2D);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR_MIPMAP_LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::REPEAT));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::REPEAT));
    }
    m_textures[name] = tex;
    return tex;
}

void ParticleRenderer::draw(const Mat4& clip, const std::vector<ParticleQuad>& quads)
{
    if (!m_program || quads.empty()) return;
    // Two triangles a quad.
    m_scratch.clear();
    m_scratch.reserve(quads.size() * 6 * kFloats);
    for (const auto& q : quads) {
        for (int k : {0, 1, 2, 0, 2, 3}) {
            const ParticleVertex& v = q.v[k];
            m_scratch.insert(m_scratch.end(), {v.x, v.y, v.z, v.u, v.v, v.r, v.g, v.b, v.a});
        }
    }
    gl::UseProgram(m_program);
    gl::UniformMatrix4fv(m_u_clip, 1, gl::FALSE_, clip.m);
    gl::Uniform1i(m_u_tex, 0);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindVertexArray(m_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(m_scratch.size() * sizeof(float)), m_scratch.data(), gl::STREAM_DRAW);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::FALSE_);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    // Runs of quads drawn the same way go in one call.
    size_t start = 0;
    while (start < quads.size()) {
        size_t end = start + 1;
        while (end < quads.size() && quads[end].texture == quads[start].texture && quads[end].blend == quads[start].blend) ++end;
        const uint8_t blend = quads[start].blend;
        if (blend == 1) gl::BlendFunc(gl::SRC_ALPHA, gl::ONE);
        else if (blend == 2) gl::BlendFunc(kDstColor, kZero);
        else gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Uniform1f(m_u_multiply, blend == 2 ? 1.0f : 0.0f);
        gl::BindTexture(gl::TEXTURE_2D, quads[start].texture);
        gl::DrawArrays(gl::TRIANGLES, static_cast<GLint>(start * 6), static_cast<GLsizei>((end - start) * 6));
        start = end;
    }
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::BLEND);
}

} // namespace genie::gfx
