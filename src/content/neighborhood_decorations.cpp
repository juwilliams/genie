#include "content/neighborhood_decorations.h"

#include "content/binary_reader.h"
#include "content/property_set.h"

#include <format>

namespace genie {
namespace {

// Stored as (x, y, z) after a version byte, followed by a 2D bounding box.
DecorationPosition read_position(BinaryReader& r)
{
    r.u8();
    DecorationPosition p;
    p.x = r.f32();
    p.y = r.f32();
    p.z = r.f32();
    r.skip(16); // bounding box min/max
    return p;
}

RoadDecoration read_road(BinaryReader& r)
{
    RoadDecoration road;
    road.position = read_position(r);
    r.u8(); // object version
    for (auto& c : road.corners) {
        c[0] = r.f32();
        c[1] = r.f32();
        c[2] = r.f32();
        r.skip(8);
    }
    road.piece_id = r.u32();
    road.under_texture_id = r.u32();
    road.flags = r.u8();
    road.connections = r.u8();
    const uint32_t addons = r.u32();
    if (static_cast<size_t>(addons) * 24 > r.remaining()) {
        r.skip(r.remaining() + 1);
        return road;
    }
    r.skip(static_cast<size_t>(addons) * 24);
    return road;
}

bool count_ok(BinaryReader& r, uint32_t count, size_t min_size)
{
    return r.ok() && static_cast<size_t>(count) * min_size <= r.remaining();
}

} // namespace

std::string RoadDecoration::texture_name(std::string_view prefix, std::string_view suffix) const
{
    return std::format("{}{:08x}{}", prefix, piece_id | 0x04, suffix);
}

std::string BridgeDecoration::model_name() const
{
    return std::format("{:04x}-bridge_cres", road.piece_id >> 16);
}

std::optional<NeighborhoodDecorations> NeighborhoodDecorations::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    NeighborhoodDecorations d;
    d.version = r.u32();

    r.u16(); // flora section version
    uint32_t n = r.u32();
    if (!count_ok(r, n, 38)) {
        error = "flora section is invalid";
        return std::nullopt;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        ObjectDecoration o;
        o.position = read_position(r);
        r.u8(); // object version
        o.rotation_deg = r.f32();
        o.guid = r.u32();
        d.flora.push_back(o);
    }

    r.u16();
    n = r.u32();
    if (!count_ok(r, n, 29)) {
        error = "road section is invalid";
        return std::nullopt;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) d.roads.push_back(read_road(r));

    r.u16();
    n = r.u32();
    if (!count_ok(r, n, 29)) {
        error = "bridge section is invalid";
        return std::nullopt;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        BridgeDecoration b;
        b.road = read_road(r);
        const uint8_t version = r.u8();
        for (float& v : b.offset) v = r.f32();
        for (float& v : b.orientation) v = r.f32();
        r.skip(12);
        if (version < 2) {
            b.offset[0] *= 1.25f;
            b.offset[1] *= 1.25f;
        }
        d.bridges.push_back(b);
    }

    r.u16();
    n = r.u32();
    if (!count_ok(r, n, 38)) {
        error = "prop section is invalid";
        return std::nullopt;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        ObjectDecoration o;
        o.position = read_position(r);
        r.u8();
        o.guid = r.u32();
        o.rotation_deg = r.f32();
        d.props.push_back(o);
    }
    if (!r.ok()) {
        error = "neighborhood decorations truncated";
        return std::nullopt;
    }
    return d;
}

std::unordered_map<uint32_t, std::string> load_neighborhood_objects(const ResourceIndex& index, size_t* failures)
{
    std::unordered_map<uint32_t, std::string> out;
    size_t failed = 0;
    for (const ResourceKey& key : index.keys_of_type(type_ids::NeighborhoodObject)) {
        std::string error;
        auto data = index.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        const auto guid = props ? props->get_u32("guid") : std::nullopt;
        const std::string* model = props ? props->get("modelname") : nullptr;
        if (!guid || !model || model->empty()) {
            ++failed;
            continue;
        }
        std::string name = *model;
        if (name.size() < 5 || name.compare(name.size() - 5, 5, "_cres") != 0) name += "_cres";
        out[*guid] = std::move(name);
    }
    if (failures) *failures = failed;
    return out;
}

} // namespace genie
