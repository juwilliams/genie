#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t NeighborhoodTerrain = 0xABCB5DA4;
} // namespace type_ids

// Neighborhood height field. Heights are stored per vertex in a
// (width+1) x (height+1) style grid; the grid dimensions come from the data.
struct NeighborhoodTerrain {
    static constexpr float kGridSize = 10.0f; // world units between vertices

    uint32_t version = 0;
    int width = 0;   // in tiles
    int height = 0;
    float sea_level = 0;
    std::string terrain_type; // e.g. temperate, desert

    int grid_w = 0; // vertex columns
    int grid_h = 0; // vertex rows
    std::vector<float> heights; // grid_w * grid_h, x-major rows: heights[z * grid_w + x]

    float height_at(int x, int z) const { return heights[static_cast<size_t>(z) * grid_w + x]; }

    static std::optional<NeighborhoodTerrain> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
