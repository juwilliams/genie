#include "content/terrain.h"

#include "content/binary_reader.h"

#include <format>

namespace genie {
namespace {

std::string prefixed_string(BinaryReader& r)
{
    const uint32_t n = r.u32();
    if (n > r.remaining()) {
        r.skip(r.remaining() + 1);
        return {};
    }
    return r.fixed_string(n);
}

} // namespace

std::optional<NeighborhoodTerrain> NeighborhoodTerrain::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    NeighborhoodTerrain t;
    const uint32_t id = r.u32();
    if (id != type_ids::NeighborhoodTerrain) {
        error = std::format("terrain has unexpected id 0x{:08X}", id);
        return std::nullopt;
    }
    t.version = r.u32();
    t.width = r.i32();
    t.height = r.i32();
    t.sea_level = r.f32();
    if (t.version <= 2) {
        error = std::format("terrain version {} is too old", t.version);
        return std::nullopt;
    }
    t.terrain_type = prefixed_string(r);

    // Embedded 2D float array: id, version, name, width, height, values.
    r.u32();
    r.u32();
    prefixed_string(r);
    t.grid_w = r.i32();
    t.grid_h = r.i32();
    if (!r.ok() || t.grid_w <= 1 || t.grid_h <= 1 || t.grid_w > 4096 || t.grid_h > 4096) {
        error = std::format("terrain height grid has bad size {}x{}", t.grid_w, t.grid_h);
        return std::nullopt;
    }
    const size_t count = static_cast<size_t>(t.grid_w) * t.grid_h;
    if (r.remaining() < count * 4) {
        error = std::format("terrain height grid truncated ({} of {} values)", r.remaining() / 4, count);
        return std::nullopt;
    }
    t.heights.resize(count);
    for (size_t i = 0; i < count; ++i) t.heights[i] = r.f32();
    return t;
}

} // namespace genie
