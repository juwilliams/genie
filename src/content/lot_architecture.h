#pragma once

#include "content/dbpf.h"
#include "content/resource_index.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotStringMap = 0xCAC4FC40; // id -> name tables (floor and wall coverings)
inline constexpr uint32_t Lot3DArray = 0x2A51171B;   // per-level grids (floor patterns, elevation, ...)
inline constexpr uint32_t LotWallGraph = 0x0A284D0B; // wall graph (also gives the lowest level)
inline constexpr uint32_t LotWallLayer = 0x8A84D7B0; // wall type and coverings per wall segment
inline constexpr uint32_t CatalogObject = 0xCCA8E925; // buy/build catalog entry (property set)
} // namespace type_ids

// Lot-package instances of the architecture resources; all use the local group.
namespace lot_instances {
inline constexpr uint32_t WallMap = 13;
inline constexpr uint32_t FloorMap = 14;
inline constexpr uint32_t FloorPatterns = 0;
inline constexpr uint32_t Elevation = 1;
inline constexpr uint32_t WallGraph = 0x18;
inline constexpr uint32_t WallLayer = 4;
} // namespace lot_instances

// "cStringMap": small ids used in the grids, mapped to covering names or
// catalog GUIDs written in hex.
struct StringMap {
    struct Entry {
        uint16_t id = 0;
        std::string value;
    };
    std::vector<Entry> entries;

    const std::string* find(uint16_t id) const;
    static std::optional<StringMap> parse(std::span<const uint8_t> data, std::string& error);
};

// "c3DArray": `depth` levels of width x height cells, stored per level with
// x as the outer index (cell = x * height + y).
struct Array3D {
    int32_t width = 0;
    int32_t height = 0;
    int32_t depth = 0;
    size_t element_size = 0;
    std::vector<uint8_t> data;

    const uint8_t* cell(int level, int x, int y) const;
    float f32(int level, int x, int y) const;
    uint16_t u16(int level, int x, int y, int component) const;
    static std::optional<Array3D> parse(std::span<const uint8_t> data, std::string& error);
};

// "cWallGraph": wall corners and the wall segments between them.
struct WallGraph {
    struct Position {
        int32_t id = 0;
        float x = 0, y = 0;
        int32_t level = 0;
    };
    struct Line {
        int32_t layer = 0, from = 0, room1 = 0, to = 0, room2 = 0;
    };
    int32_t base_floor = 0; // level of the grids' first layer (negative with basements)
    int32_t width = 0, height = 0, floors = 0;
    std::vector<Position> positions;
    std::vector<int32_t> rooms;
    std::vector<Line> lines;

    static std::optional<WallGraph> parse(std::span<const uint8_t> data, std::string& error);
};

// "cWallLayer": per wall segment (wall graph line layer id), its kind and
// the coverings on its two sides (ids in the wall map, 0xFFFF = none).
struct WallLayer {
    enum Type : int32_t {
        Normal = 1,
        ThinFence = 2,
        Roof = 3, // gable wall under a roof
        DeckInvis = 4,
        Deck = 16,
        Foundation = 23,
        Deck2 = 24,
        Deck3 = 26,
        Pool = 29,
        // Types above 255 are fences, named by their catalog GUID.
    };
    struct Entry {
        int32_t id = 0;
        int32_t type = 0;
        uint16_t pattern1 = 0xFFFF; // left side, looking from the line's start to its end
        uint16_t pattern2 = 0xFFFF; // right side
    };
    std::unordered_map<int32_t, Entry> walls;

    static std::optional<WallLayer> parse(std::span<const uint8_t> data, std::string& error);
};

// The parts of a lot's architecture the lot view draws.
struct LotArchitecture {
    StringMap floor_map;
    Array3D floor_patterns; // four u16 pattern ids per tile, one per triangle
    Array3D elevation;      // float height per tile corner
    int32_t base_floor = 0;
    // Walls; empty when the lot has none.
    StringMap wall_map;
    WallGraph wall_graph;
    WallLayer wall_layer;
    std::string walls_error; // why there are no walls, if they couldn't be read

    static std::optional<LotArchitecture> load(const DbpfPackage& package, std::string& error);
};

// Floor triangles sharing one material: interleaved position(3) normal(3)
// uv(2) in the lot's own space (Z up, one unit per tile).
struct LotMesh {
    std::string material; // TXMT name without "_txmt"
    std::vector<float> vertices;
    std::vector<uint32_t> indices;
};

inline constexpr float kFloorThickness = 0.15f;
inline constexpr const char* kFloorEdgeMaterial = "floor-edge";
inline constexpr const char* kFloorFallbackMaterial = "floor-grid";

// The material for one floor map value: a catalog GUID (hex) is looked up
// with `catalog`; otherwise the value names the covering itself.
std::string floor_material_name(const std::string& value, const std::function<const std::string*(uint32_t)>& catalog);

inline constexpr float kWallHeight = 3.0f;
inline constexpr float kWallThickness = 0.075f; // half the wall's width
inline constexpr const char* kWallTopMaterial = "wall_top";
inline constexpr const char* kWallFallbackMaterial = "wall_wallboard";

// The material for one wall map value, like floor_material_name. Empty when
// the covering is drawn as nothing.
std::string wall_material_name(const std::string& value, const std::function<const std::string*(uint32_t)>& catalog);

// Builds every floor tile, plus the visible edges of floors above the ground
// (named kFloorEdgeMaterial). `material_of` maps a floor map value to a material.
std::vector<LotMesh> build_floors(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of);

// Builds the walls, with their tops (named kWallTopMaterial) and the ends of
// free-standing walls. Gable walls under roofs and fence rails are left out.
// `material_of` maps a wall map value to a material; empty means no surface.
std::vector<LotMesh> build_walls(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of);

// Catalog GUID -> material name, from every catalog entry that names one.
std::unordered_map<uint32_t, std::string> load_catalog_materials(const ResourceIndex& index, size_t& failures);

} // namespace genie
