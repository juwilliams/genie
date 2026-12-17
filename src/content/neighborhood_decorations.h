#pragma once

#include "content/resource_index.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t NeighborhoodDecorations = 0xABD0DC63; // trees, roads, bridges, props
inline constexpr uint32_t NeighborhoodObject = 0x6D619378;      // property set: guid -> model name
} // namespace type_ids

// Positions are in the game's world space: x/y across the ground, z up.
struct DecorationPosition {
    float x = 0, y = 0, z = 0;
};

struct ObjectDecoration {
    DecorationPosition position;
    float rotation_deg = 0; // around the up axis
    uint32_t guid = 0;      // neighborhood object id
};

struct RoadDecoration {
    DecorationPosition position;
    float corners[4][3] = {};
    uint32_t piece_id = 0;
    uint32_t under_texture_id = 0;
    uint8_t flags = 0;
    uint8_t connections = 0; // bit 0: -x, 1: +y, 2: +x, 3: -y neighbour

    // Name of the road texture, given the terrain's format ("new_roads_{}_txtr").
    std::string texture_name(std::string_view prefix, std::string_view suffix) const;
};

struct BridgeDecoration {
    RoadDecoration road;
    float offset[3] = {};
    float orientation[4] = {0, 0, 0, 1}; // quaternion x, y, z, w
    std::string model_name() const;       // "%04x-bridge_cres"
};

struct NeighborhoodDecorations {
    uint32_t version = 0;
    std::vector<ObjectDecoration> flora;
    std::vector<RoadDecoration> roads;
    std::vector<BridgeDecoration> bridges;
    std::vector<ObjectDecoration> props;

    static std::optional<NeighborhoodDecorations> parse(std::span<const uint8_t> data, std::string& error);
};

// Maps neighborhood object guids to their model (CRES) resource names.
std::unordered_map<uint32_t, std::string> load_neighborhood_objects(const ResourceIndex& index, size_t* failures = nullptr);

} // namespace genie
