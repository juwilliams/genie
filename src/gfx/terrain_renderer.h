#pragma once

#include "content/terrain.h"
#include "gfx/lamps.h"
#include "gfx/lighting.h"
#include "gfx/math.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace genie::gfx {

// Draws a neighborhood height field with simple directional lighting and a
// flat water plane at sea level, textured with the game's terrain textures.
class TerrainRenderer {
public:
    TerrainRenderer() = default;
    ~TerrainRenderer();
    TerrainRenderer(const TerrainRenderer&) = delete;
    TerrainRenderer& operator=(const TerrainRenderer&) = delete;

    bool init(std::string& error);
    void upload(const NeighborhoodTerrain& terrain);
    // Optional surface textures (RGBA8). Missing ones fall back to flat colors.
    // LightMap is the game's neighbourhood light map, used when the lighting
    // asks for it (Lighting::terrain_light_map).
    enum Slot { Smooth = 0, Rough = 1, Beach = 2, LightMap = 3, SlotCount = 4 };
    void set_texture(Slot slot, int width, int height, const std::vector<uint8_t>& rgba);
    void draw(const Mat4& view_proj, const Vec3& eye); // ground, then water
    // Leaves out the ground inside rectangles of scene x and z (min x, min z,
    // max x, max z): lots that draw their own ground, which can be dug out
    // below it. At most kMaxCutouts of them; the rest are ignored.
    static constexpr size_t kMaxCutouts = 32;
    void set_cutouts(std::vector<std::array<float, 4>> cutouts) { m_cutouts = std::move(cutouts); }
    // `lamps` light the ground near them at night.
    void draw_ground(const Mat4& view_proj, const Lighting& lighting, const LampGrid* lamps = nullptr);
    void draw_water(const Mat4& view_proj, const Vec3& eye, const Lighting& lighting);

    // World-space centre and size, for framing the camera.
    Vec3 center() const { return m_center; }
    float extent() const { return m_extent; }
    float sea_level() const { return m_sea_level; }
    bool loaded() const { return m_index_count > 0; }

private:
    void release_mesh();

    unsigned m_program = 0;
    unsigned m_water_program = 0;
    unsigned m_vao = 0, m_vbo = 0, m_ibo = 0;
    unsigned m_water_vao = 0, m_water_vbo = 0;
    int m_index_count = 0;
    int m_u_vp = -1, m_u_sea = -1, m_u_has = -1;
    unsigned m_textures[SlotCount] = {};
    bool m_has[SlotCount] = {};
    int m_uw_vp = -1, m_uw_eye = -1;
    Vec3 m_center;
    float m_extent = 0;
    float m_sea_level = 0;
    std::vector<std::array<float, 4>> m_cutouts;
};

} // namespace genie::gfx
