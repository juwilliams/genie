#pragma once

#include "gfx/lighting.h"
#include "gfx/math.h"

#include <cstdint>
#include <string>
#include <vector>

namespace genie::gfx {

// Draws an open lot's own ground, painted the way the game paints it (a
// base texture with up to 32 painted textures blended over it by per-lot
// masks), and its water (ponds and pools) as a moving, see-through surface.
class LotTerrainRenderer {
public:
    struct Image {
        int width = 0, height = 0;
        std::vector<uint8_t> rgba;
    };

    LotTerrainRenderer() = default;
    ~LotTerrainRenderer();
    LotTerrainRenderer(const LotTerrainRenderer&) = delete;
    LotTerrainRenderer& operator=(const LotTerrainRenderer&) = delete;

    bool init(std::string& error);

    // Ground triangles: position(3) normal(3) in the lot's space (one unit per
    // tile). `masks` are mask_width x mask_height coverage values, one per
    // paint, row by row (four points per tile).
    void set_ground(const std::vector<float>& vertices, const std::vector<uint32_t>& indices, const Image& base,
        const std::vector<Image>& paints, int mask_width, int mask_height, const std::vector<std::vector<uint8_t>>& masks);
    // New coverage for the paints already set (the same number, the same
    // size); false if they don't match, and nothing changes.
    bool update_masks(int mask_width, int mask_height, const std::vector<std::vector<uint8_t>>& masks);
    // Water triangles, laid out like the ground's.
    void set_water(const std::vector<float>& vertices, const std::vector<uint32_t>& indices);
    void clear();
    bool has_ground() const { return m_ground.count > 0; }

    // `world` maps the lot's space to the scene; `lighting` is in scene space.
    // `lamps` light the ground at night (at most 32, nearest first).
    void draw_ground(const Mat4& view_proj, const Mat4& world, const Lighting& lighting, const std::vector<PointLight>& lamps = {});
    // `eye` is the camera in scene space; `time` in seconds moves the ripples.
    void draw_water(const Mat4& view_proj, const Mat4& world, const Vec3& eye, const Lighting& lighting, float time);

private:
    struct Mesh {
        unsigned vao = 0, vbo = 0, ibo = 0;
        int count = 0;
    };
    static void upload(Mesh& mesh, const std::vector<float>& vertices, const std::vector<uint32_t>& indices);
    static void release(Mesh& mesh);

    unsigned m_ground_program = 0, m_water_program = 0;
    Mesh m_ground, m_water;
    unsigned m_base = 0, m_paints = 0, m_masks = 0;
    int m_paint_count = 0;
    float m_mask_size[2] = {1, 1};
};

} // namespace genie::gfx
