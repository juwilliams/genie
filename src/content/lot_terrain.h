#pragma once

#include "content/dbpf.h"
#include "content/lot_architecture.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t Lot2DArray = 0x6B943B43;  // per-corner grids: paint masks, water heights
inline constexpr uint32_t LotTextures = 0x4B58975B; // "LTTX": the ground's base and paint textures
inline constexpr uint32_t LotPool = 0x0C900FDB;     // pools on the lot
} // namespace type_ids

namespace lot_instances {
inline constexpr uint32_t GroundTextures = 0;
inline constexpr uint32_t WaterHeights = 15222;
inline constexpr uint32_t FirstPaintMask = 0x5CBC; // one per paint texture, in order
inline constexpr uint32_t Pools = 0;
} // namespace lot_instances

// "c2DArray": width x height cells stored with y as the outer index
// (cell = y * width + x), unlike the 3D arrays.
struct Array2D {
    int32_t width = 0;
    int32_t height = 0;
    size_t element_size = 0;
    std::vector<uint8_t> data;

    static std::optional<Array2D> parse(std::span<const uint8_t> data, std::string& error);
};

// "LTTX": the texture under the whole lot and the textures painted over it.
struct LotTextures {
    int32_t width = 0, height = 0; // tiles
    std::string base;
    std::vector<std::string> paints;

    static std::optional<LotTextures> parse(std::span<const uint8_t> data, std::string& error);
};

// One pool: a rectangle of tiles dug down one level, its water `depth`
// below the ground around it.
struct LotPool {
    int32_t id = 0;
    float x = 0, y = 0;
    int32_t level = 0;
    int32_t x_size = 0, y_size = 0;
    float depth = 0.25f;

    static std::optional<std::vector<LotPool>> parse_all(std::span<const uint8_t> data, std::string& error);
};

// The lot's ground: how it is painted and where water stands on it.
struct LotGround {
    LotTextures textures;
    // One mask per paint texture: (4 * tiles + 1) points per side, four per
    // tile, 0-255 coverage, stored y-major like every 2D array.
    int32_t mask_width = 0, mask_height = 0;
    std::vector<std::vector<uint8_t>> masks;
    Array2D water; // float water level per tile corner (empty if missing)
    std::vector<LotPool> pools;

    static std::optional<LotGround> load(const DbpfPackage& package, std::string& error);
};

// Triangles in the lot's own space (Z up, one unit per tile): position(3)
// normal(3) per vertex.
struct LotSurface {
    std::vector<float> vertices;
    std::vector<uint32_t> indices;
};

// The ground at ground level, with holes where floors or pools replace it.
LotSurface build_ground(const LotArchitecture& arch);

// Water: ponds where the water level stands above the ground, and the water
// in pools.
LotSurface build_water(const LotArchitecture& arch, const LotGround& ground);

} // namespace genie
