#include "gfx/renderer2d.h"

#include "gfx/gl.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace genie::gfx {
namespace {

const char* kVS = R"(#version 450 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform mat4 u_proj;
out vec2 v_uv;
out vec4 v_color;
void main() {
    v_uv = a_uv;
    v_color = a_color;
    gl_Position = u_proj * vec4(a_pos, 0.0, 1.0);
}
)";

const char* kFS = R"(#version 450 core
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
out vec4 o_color;
void main() {
    o_color = texture(u_tex, v_uv) * v_color;
}
)";

unsigned compile_shader(GLenum type, const char* src, std::string& error)
{
    GLuint s = gl::CreateShader(type);
    gl::ShaderSource(s, 1, &src, nullptr);
    gl::CompileShader(s);
    GLint ok = 0;
    gl::GetShaderiv(s, gl::COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        gl::GetShaderiv(s, gl::INFO_LOG_LENGTH, &len);
        std::string log(static_cast<size_t>(std::max(len, 1)), '\0');
        gl::GetShaderInfoLog(s, len, nullptr, log.data());
        error = "shader compile failed: " + log;
        gl::DeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

unsigned compile_program(const char* vs_src, const char* fs_src, std::string& error)
{
    GLuint vs = compile_shader(gl::VERTEX_SHADER, vs_src, error);
    if (!vs) return 0;
    GLuint fs = compile_shader(gl::FRAGMENT_SHADER, fs_src, error);
    if (!fs) {
        gl::DeleteShader(vs);
        return 0;
    }
    GLuint p = gl::CreateProgram();
    gl::AttachShader(p, vs);
    gl::AttachShader(p, fs);
    gl::LinkProgram(p);
    gl::DeleteShader(vs);
    gl::DeleteShader(fs);
    GLint ok = 0;
    gl::GetProgramiv(p, gl::LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        gl::GetProgramiv(p, gl::INFO_LOG_LENGTH, &len);
        std::string log(static_cast<size_t>(std::max(len, 1)), '\0');
        gl::GetProgramInfoLog(p, len, nullptr, log.data());
        error = "program link failed: " + log;
        gl::DeleteProgram(p);
        return 0;
    }
    return p;
}

Texture::~Texture()
{
    if (m_id) gl::DeleteTextures(1, &m_id);
}

Renderer2D::~Renderer2D()
{
    m_white.reset();
    if (m_vbo) gl::DeleteBuffers(1, &m_vbo);
    if (m_vao) gl::DeleteVertexArrays(1, &m_vao);
    if (m_program) gl::DeleteProgram(m_program);
}

bool Renderer2D::init(std::string& error)
{
    m_program = compile_program(kVS, kFS, error);
    if (!m_program) return false;
    m_u_proj = gl::GetUniformLocation(m_program, "u_proj");
    gl::UseProgram(m_program);
    gl::Uniform1i(gl::GetUniformLocation(m_program, "u_tex"), 0);

    gl::GenVertexArrays(1, &m_vao);
    gl::GenBuffers(1, &m_vbo);
    gl::BindVertexArray(m_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_vbo);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 2, gl::FLOAT, gl::FALSE_, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, x)));
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, gl::FALSE_, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, u)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, gl::TRUE_, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, r)));
    gl::BindVertexArray(0);

    const uint8_t white[4] = {255, 255, 255, 255};
    m_white = create_texture(1, 1, white);
    return true;
}

std::unique_ptr<Texture> Renderer2D::create_texture(int width, int height, const uint8_t* rgba, bool repeat)
{
    flush(); // queued quads must draw with their own texture before the binding changes
    std::unique_ptr<Texture> t(new Texture());
    t->m_width = width;
    t->m_height = height;
    gl::GenTextures(1, &t->m_id);
    gl::BindTexture(gl::TEXTURE_2D, t->m_id);
    gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, rgba);
    gl::GenerateMipmap(gl::TEXTURE_2D);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(repeat ? gl::LINEAR_MIPMAP_LINEAR : gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
    const GLint wrap = static_cast<GLint>(repeat ? gl::REPEAT : gl::CLAMP_TO_EDGE);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, wrap);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, wrap);
    m_batch_tex = 0; // binding changed
    return t;
}

void Renderer2D::update_texture(Texture& texture, const uint8_t* rgba)
{
    flush(); // quads already queued draw with the old pixels
    gl::BindTexture(gl::TEXTURE_2D, texture.m_id);
    gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), texture.m_width, texture.m_height, 0, gl::RGBA,
        gl::UNSIGNED_BYTE, rgba);
    gl::GenerateMipmap(gl::TEXTURE_2D);
    m_batch_tex = 0; // binding changed
}

void Renderer2D::set_logical_size(float w, float h)
{
    m_logical_w = std::max(1.0f, w);
    m_logical_h = std::max(1.0f, h);
    begin(m_window_w, m_window_h);
}

void Renderer2D::set_ui_scale(float scale)
{
    flush(); // what's queued draws as it was laid out
    if (m_ui_scale == 1.0f) {
        m_real_w = m_window_w;
        m_real_h = m_window_h;
    }
    m_ui_scale = scale > 0.0f ? scale : 1.0f;
    begin(m_real_w, m_real_h);
}

void Renderer2D::begin(int window_w, int window_h)
{
    // Scaled, the size given is the layouts'; the window stays the same.
    m_window_w = m_ui_scale == 1.0f ? std::max(1, window_w) : m_real_w;
    m_window_h = m_ui_scale == 1.0f ? std::max(1, window_h) : m_real_h;
    // Letterbox: largest viewport with the logical aspect ratio, centered.
    const float scale = std::min(m_window_w / m_logical_w, m_window_h / m_logical_h);
    m_vp_w = static_cast<int>(std::lround(m_logical_w * scale));
    m_vp_h = static_cast<int>(std::lround(m_logical_h * scale));
    m_vp_x = (m_window_w - m_vp_w) / 2;
    m_vp_y = (m_window_h - m_vp_h) / 2;
}

void Renderer2D::window_to_logical(float wx, float wy, float& lx, float& ly) const
{
    lx = (wx - static_cast<float>(m_vp_x)) * m_logical_w / static_cast<float>(m_vp_w);
    ly = (wy - static_cast<float>(m_vp_y)) * m_logical_h / static_cast<float>(m_vp_h);
}

void Renderer2D::push_quad(unsigned tex, const FRect& src_d, float u0, float v0, float u1, float v1, Color c)
{
    const FRect d{src_d.x * m_sx + m_tx, src_d.y * m_sy + m_ty, src_d.w * m_sx, src_d.h * m_sy};
    if (tex != m_batch_tex) {
        flush();
        m_batch_tex = tex;
    }
    const Vertex a{d.x, d.y, u0, v0, c.r, c.g, c.b, c.a};
    const Vertex b{d.x + d.w, d.y, u1, v0, c.r, c.g, c.b, c.a};
    const Vertex cc{d.x + d.w, d.y + d.h, u1, v1, c.r, c.g, c.b, c.a};
    const Vertex e{d.x, d.y + d.h, u0, v1, c.r, c.g, c.b, c.a};
    m_vertices.insert(m_vertices.end(), {a, b, cc, a, cc, e});
}

void Renderer2D::draw(const Texture& tex, const FRect* src, const FRect& dst, Color tint)
{
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (src) {
        u0 = src->x / tex.width();
        v0 = src->y / tex.height();
        u1 = (src->x + src->w) / tex.width();
        v1 = (src->y + src->h) / tex.height();
    }
    push_quad(tex.id(), dst, u0, v0, u1, v1, tint);
}

void Renderer2D::fill_rect(const FRect& dst, Color color) { push_quad(m_white->id(), dst, 0, 0, 1, 1, color); }

void Renderer2D::flush()
{
    if (m_vertices.empty()) return;
    // Viewport uses GL's bottom-left origin.
    gl::Viewport(m_vp_x, m_window_h - m_vp_y - m_vp_h, m_vp_w, m_vp_h);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFunc(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
    gl::UseProgram(m_program);
    // Orthographic: logical (0,0) top-left to (w,h) bottom-right.
    const float l = 0, r = m_logical_w, t = 0, b = m_logical_h;
    const float proj[16] = {
        2 / (r - l), 0, 0, 0,
        0, 2 / (t - b), 0, 0,
        0, 0, -1, 0,
        -(r + l) / (r - l), -(t + b) / (t - b), 0, 1,
    };
    gl::UniformMatrix4fv(m_u_proj, 1, gl::FALSE_, proj);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, m_batch_tex);
    gl::BindVertexArray(m_vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m_vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(m_vertices.size() * sizeof(Vertex)), m_vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<GLsizei>(m_vertices.size()));
    gl::BindVertexArray(0);
    m_vertices.clear();
}

} // namespace genie::gfx
