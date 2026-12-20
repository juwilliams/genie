#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace genie::gfx {

struct Color {
    uint8_t r = 255, g = 255, b = 255, a = 255;
};

struct FRect {
    float x = 0, y = 0, w = 0, h = 0;
};

// GPU texture owned by the caller (RAII).
class Texture {
public:
    ~Texture();
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;

    int width() const { return m_width; }
    int height() const { return m_height; }
    unsigned id() const { return m_id; }

private:
    friend class Renderer2D;
    Texture() = default;
    unsigned m_id = 0;
    int m_width = 0;
    int m_height = 0;
};

// Batched textured-quad renderer on OpenGL 4.5, drawing in a fixed "logical"
// coordinate space that is letterboxed into the window.
class Renderer2D {
public:
    Renderer2D() = default;
    ~Renderer2D();
    Renderer2D(const Renderer2D&) = delete;
    Renderer2D& operator=(const Renderer2D&) = delete;

    bool init(std::string& error);

    std::unique_ptr<Texture> create_texture(int width, int height, const uint8_t* rgba, bool repeat = false);
    // Replaces a texture's pixels (same size), for pictures that change, such as videos.
    void update_texture(Texture& texture, const uint8_t* rgba);

    // Begin a frame for a window of the given pixel size.
    void begin(int window_w, int window_h);
    void set_logical_size(float w, float h);
    float logical_width() const { return m_logical_w; }
    float logical_height() const { return m_logical_h; }
    // Converts window pixel coordinates to logical coordinates.
    void window_to_logical(float wx, float wy, float& lx, float& ly) const;
    // Draws the 2D layer larger (scale > 1) or smaller, for the UI Scale
    // option. Call after begin() with the window's pixels: from then on
    // begin() is given the layouts' size (the window's divided by the scale)
    // and still draws to that window. 1 turns it off.
    void set_ui_scale(float scale);
    float ui_scale() const { return m_ui_scale; }

    void draw(const Texture& tex, const FRect* src, const FRect& dst, Color tint = {});
    void fill_rect(const FRect& dst, Color color);
    // Scales and moves everything drawn after it (x * sx + tx, y * sy + ty),
    // for one panel stretched to fit; reset with the identity (1, 1, 0, 0).
    void set_transform(float sx, float sy, float tx, float ty) { m_sx = sx, m_sy = sy, m_tx = tx, m_ty = ty; }
    // Submits any queued quads (call before raw GL drawing or at frame end).
    void flush();

    int viewport_x() const { return m_vp_x; }
    int viewport_y() const { return m_vp_y; }
    int viewport_w() const { return m_vp_w; }
    int viewport_h() const { return m_vp_h; }

private:
    struct Vertex {
        float x, y, u, v;
        uint8_t r, g, b, a;
    };
    void push_quad(unsigned tex, const FRect& dst, float u0, float v0, float u1, float v1, Color c);

    unsigned m_program = 0;
    unsigned m_vao = 0;
    unsigned m_vbo = 0;
    int m_u_proj = -1;
    std::unique_ptr<Texture> m_white;
    std::vector<Vertex> m_vertices;
    unsigned m_batch_tex = 0;

    float m_logical_w = 800, m_logical_h = 600;

    float m_sx = 1, m_sy = 1, m_tx = 0, m_ty = 0;
    int m_window_w = 1, m_window_h = 1;
    float m_ui_scale = 1;
    int m_real_w = 1, m_real_h = 1; // the window's pixels while scaled
    int m_vp_x = 0, m_vp_y = 0, m_vp_w = 1, m_vp_h = 1;
};

// Compiles and links a vertex+fragment program. Returns 0 and fills error on failure.
unsigned compile_program(const char* vs, const char* fs, std::string& error);

} // namespace genie::gfx
