#pragma once

#include "gfx/math.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie::gfx {

// One corner of an effect's quad: where, its texture coordinates, its colour.
struct ParticleVertex {
    float x = 0, y = 0, z = 0;
    float u = 0, v = 0;
    float r = 1, g = 1, b = 1, a = 1;
};

// A textured quad, corners in order round it.
struct ParticleQuad {
    unsigned texture = 0;
    uint8_t blend = 0; // 0 blended, 1 added, 2 multiplied
    float depth = 0;   // how far it is, for drawing the far ones first
    ParticleVertex v[4];
};

// Draws effects' particles and decals: unlit textured quads that test depth
// but don't write it.
class ParticleRenderer {
public:
    using TextureLoader = std::function<bool(const std::string& name, std::vector<uint8_t>& rgba, int& w, int& h)>;

    ParticleRenderer() = default;
    ~ParticleRenderer();
    ParticleRenderer(const ParticleRenderer&) = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    bool init(std::string& error);
    bool ready() const { return m_program != 0; }
    void set_texture_loader(TextureLoader loader) { m_loader = std::move(loader); }

    // A texture by name, loaded the first time; 0 when it can't be had.
    unsigned texture(const std::string& name);

    // Draws the quads in order (sort them first for blending); `clip` maps
    // their space to clip space.
    void draw(const Mat4& clip, const std::vector<ParticleQuad>& quads);

private:
    TextureLoader m_loader;
    std::unordered_map<std::string, unsigned> m_textures;
    unsigned m_program = 0, m_vao = 0, m_vbo = 0;
    int m_u_clip = -1, m_u_tex = -1, m_u_multiply = -1;
    std::vector<float> m_scratch;
};

} // namespace genie::gfx
