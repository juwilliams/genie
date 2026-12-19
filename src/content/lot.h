#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotInfo = 0x0BF999E7; // per-lot placement record in a neighborhood package
} // namespace type_ids

// Where a lot sits in its neighborhood. Sizes and locations are in
// neighborhood grid cells (10 world units each).
struct LotInfo {
    uint16_t version = 0;
    uint32_t width = 0;
    uint32_t depth = 0;
    uint8_t lot_type = 0;
    uint8_t roads_along_edges = 0;
    uint8_t creation_front_edge = 0;
    uint32_t location_x = 0;
    uint32_t location_y = 0;
    float height = 0; // world height of the lot surface
    int32_t lot_id = 0;
    uint8_t front_edge = 0;
    std::string name;
    std::string description; // a community lot's description (a house's is its other address)

    static std::optional<LotInfo> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
