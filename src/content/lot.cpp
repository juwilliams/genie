#include "content/lot.h"

#include "content/binary_reader.h"

#include <format>

namespace genie {

std::optional<LotInfo> LotInfo::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    LotInfo lot;
    lot.version = r.u16();
    if (lot.version < 12) {
        error = std::format("lot info version {} is not supported", lot.version);
        return std::nullopt;
    }

    // Nested base lot info: the lot as it was created.
    const uint16_t base = r.u16();
    lot.width = r.u32();
    lot.depth = r.u32();
    lot.lot_type = r.u8();
    lot.roads_along_edges = r.u8();
    lot.creation_front_edge = r.u8();
    if (base >= 5) r.u32(); // flags
    if (base > 5) {
        lot.name = r.str32();
        lot.description = r.str32();
    }
    if (base > 3) {
        const uint32_t heights = r.u32();
        if (static_cast<size_t>(heights) * 4 > r.remaining()) {
            error = "lot info height table is invalid";
            return std::nullopt;
        }
        r.skip(static_cast<size_t>(heights) * 4);
    }
    if (base > 6) r.f32(); // road height at creation
    if (base > 7) r.u32();
    if (base == 11) r.skip(14); // apartment data

    lot.location_x = r.u32();
    lot.location_y = r.u32();
    lot.height = r.f32();
    lot.lot_id = r.i32();
    lot.front_edge = r.u8();
    if (!r.ok()) {
        error = "lot info truncated";
        return std::nullopt;
    }
    if (lot.width == 0 || lot.depth == 0 || lot.width > 64 || lot.depth > 64) {
        error = "lot info has an invalid size";
        return std::nullopt;
    }
    return lot;
}

} // namespace genie
