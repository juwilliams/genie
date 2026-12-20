#pragma once

#include "content/dbpf.h"
#include "content/lot_openings.h"
#include "content/resource_index.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotStringMap = 0xCAC4FC40; // id -> name tables (floor and wall coverings)
inline constexpr uint32_t Lot3DArray = 0x2A51171B;   // per-level grids (floor patterns, elevation, ...)
inline constexpr uint32_t LotWallGraph = 0x0A284D0B; // wall graph (also gives the lowest level)
inline constexpr uint32_t LotWallLayer = 0x8A84D7B0; // wall type and coverings per wall segment
inline constexpr uint32_t LotRoof = 0xAB9406AA;      // roof outlines
inline constexpr uint32_t CatalogRoof = 0xACA8EA06;  // roof style catalog entry (textures)
inline constexpr uint32_t CatalogTerrainPaint = 0x4DCADB7E; // terrain paint catalog entry (ground texture)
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
inline constexpr uint32_t Roof = 0;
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

// One roof as placed in build mode: a shape stretched over a rectangle
// (corner to corner; diagonal shapes use the rectangle turned 45 degrees).
struct RoofEntry {
    enum Type : int32_t {
        ShedGable = 1,
        ShedHip = 2,
        ShortGable = 3,
        LongGable = 4,
        Hip = 5,
        Mansard = 6,
        Cone = 7,
        Dome = 8,
        Octagonal = 9,
        DiagonalLongGable = 10,
        DiagonalShortGable = 11,
        DiagonalHip = 12,
        DiagonalShedGable = 13,
        DiagonalShedHip = 14,
        GreenhouseLongGable = 15,
        PagodaHip = 16,
        PagodaLongGable = 17,
        PagodaShedGable = 18,
        DiagonalPagodaHip = 19,
        DiagonalPagodaLongGable = 20,
        DiagonalPagodaShedGable = 21,
    };
    int32_t id = 0;
    float x_from = 0, y_from = 0;
    int32_t level_from = 0;
    float x_to = 0, y_to = 0;
    int32_t level_to = 0;
    int32_t type = 0;
    uint32_t pattern = 0; // roof style catalog GUID
    float angle = 0.5f;   // rise per half tile
    int32_t style = 0;

    // The lot's roofs (the resource has no class name, unlike the others).
    static std::optional<std::vector<RoofEntry>> parse_all(std::span<const uint8_t> data, std::string& error);
};

// The ground's paints as Build mode leaves them: the textures painted over
// the lot's base ground, and each one's coverage, four points per tile
// ((4 * tiles + 1) a side, 0-255), as the lot keeps them.
struct GroundPaint {
    std::vector<std::string> textures;
    int32_t mask_width = 0, mask_height = 0;
    std::vector<std::vector<uint8_t>> masks;
    bool operator==(const GroundPaint&) const = default;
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
    std::vector<RoofEntry> roofs;
    // Set once the ground has been painted in Build mode; until then the
    // lot's own paints stand.
    std::optional<GroundPaint> painted;
    // Set once water has been added or taken away in Build mode: the water
    // level at each ground corner (the elevation grid's size, y-major);
    // water stands where it's above the ground. Until then the lot's own.
    std::optional<std::vector<float>> water;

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
inline constexpr float kWallStubHeight = 0.3f;  // what's left of a lowered wall (walls down, cutaway)
inline constexpr const char* kWallTopMaterial = "wall_top";
inline constexpr const char* kWallFallbackMaterial = "wall_wallboard";

// The material for one wall map value, like floor_material_name. Empty when
// the covering is drawn as nothing.
std::string wall_material_name(const std::string& value, const std::function<const std::string*(uint32_t)>& catalog);

// Builds every floor tile, plus the visible edges of floors above the ground
// (named kFloorEdgeMaterial). `material_of` maps a floor map value to a material.
// `only_level`, if not negative, builds that level alone (an index into the grids).
std::vector<LotMesh> build_floors(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of,
    int only_level = -1);

// Builds the walls, with their tops (named kWallTopMaterial) and the ends of
// free-standing walls; gable walls follow the roofs above them. Fence rails
// are left out.
// `material_of` maps a wall map value to a material; empty means no surface.
// Door and window holes are cut where `openings` lie on a wall; `cut`, if
// given, says for each opening whether it cut any wall.
// How tall to build a wall line above its floor, at its start and its end
// (its top slopes between them): negative for its full height; both 0 to
// leave it out.
struct WallHeights {
    float from = -1, to = -1;
    bool left_out() const { return from == 0 && to == 0; }
    bool whole() const { return from < 0 && to < 0; }
    // The height at `t` (0 at the start, 1 at the end); a large number where whole.
    float at(float t) const
    {
        const float a = from < 0 ? 1e6f : from, b = to < 0 ? 1e6f : to;
        return a + (b - a) * t;
    }
    bool operator==(const WallHeights&) const = default;
};
// `height_of`, if given, says per wall line (index into the wall graph's
// lines) how tall to build it. Walls built lower keep their wallpaper's foot.
std::vector<LotMesh> build_walls(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of,
    const std::vector<WallOpening>& openings = {}, std::vector<bool>* cut = nullptr,
    const std::function<WallHeights(size_t)>& height_of = {});

// Wall views (walls down, cutaway, floor by floor).
// The level (index into the grids) a wall line stands on; -1 if its corners are missing.
int wall_line_level(const LotArchitecture& arch, size_t line);
// The wall line's kind (WallLayer::Type, or a fence's GUID).
int32_t wall_line_type(const LotArchitecture& arch, size_t line);
// Whether walls down and cutaway lower the wall line: whole walls only, not
// fences, foundations, deck or pool sides, or the gables under roofs.
bool is_lowerable_wall(const LotArchitecture& arch, size_t line);
// The highest level with any floor or wall on it (gables aside).
int top_built_level(const LotArchitecture& arch);
// The wall lines the cutaway view lowers for a camera looking from the
// direction (`toward_x`, `toward_y`) in the lot's plan: with the rooms known,
// each room's walls between the camera and its middle (walls bounding no
// room stay up); otherwise every inside wall, and the outside walls facing
// the camera with more of the house behind them.
std::vector<bool> cutaway_walls(const LotArchitecture& arch, float toward_x, float toward_y);
// Per wall line, which of its sides are indoors (bit 1 its left, bit 2 its
// right, as in build_walls); 0 for lines that aren't whole walls.
std::vector<uint8_t> indoor_sides(const LotArchitecture& arch);
// Per wall line, the rooms on its left and right (0 outdoors), as build_walls
// has its sides; `known` is false when the lot doesn't number its rooms, and
// then a side with a floor reads -1.
struct WallLineRooms {
    bool known = false;
    std::vector<std::pair<int32_t, int32_t>> sides;
};
WallLineRooms wall_line_rooms(const LotArchitecture& arch);
// A half wall (the fence-like short walls with wallpaper): it keeps its height
// in cutaway and drops only with walls down.
bool is_half_wall(const LotArchitecture& arch, size_t line);
// An outside wall: indoors on one side only.
bool is_exterior_wall(const std::vector<uint8_t>& sides, size_t line);
// Cutaway cuts the walls whose face turns at most 60 degrees from the camera
// (|cos| of the angle at least this): both front walls of a room seen from
// near a diagonal, only the one most across the view seen nearly head-on.
inline constexpr float kCutawayFacing = 0.5f;
// A room's wall drops in cutaway when its outside (away from the room's
// middle) turns toward the camera by more than this (cos of the angle):
// both front walls from a diagonal, not the side walls from straight on.
inline constexpr float kCutawayRoomFacing = 0.1f;
// How far from a corner a lowered wall slopes back down to its stub (tiles):
// one wall tile, as the game's corner wedges.
inline constexpr float kCutawayRamp = 1.0f;
// The cutaway view's walls, per wall line: those in the way lowered, and
// rising to full height where they end at a corner with an outside wall
// running back from the camera, as the game cuts them.
std::vector<WallHeights> cutaway_heights(const LotArchitecture& arch, float toward_x, float toward_y);
// Walls down: every lowerable wall lowered.
std::vector<WallHeights> walls_down_heights(const LotArchitecture& arch);
// The wall line passing through (x, y) on the level holding height z, and
// where along it (`t`: 0 at its start, 1 at its end); -1 if none.
int wall_line_through(const LotArchitecture& arch, float x, float y, float z, float& t, float tolerance = 0.05f);
// The wall line a door or window's hole lies on; -1 if none.
int wall_line_of(const LotArchitecture& arch, const WallOpening& opening);

// Catalog GUID -> material name, from every catalog entry that names one.
std::unordered_map<uint32_t, std::string> load_catalog_materials(const ResourceIndex& index, size_t& failures);

} // namespace genie
