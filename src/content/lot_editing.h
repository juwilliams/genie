#pragma once

#include "content/lot_architecture.h"

#include <cstddef>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace genie {

// Build mode's changes to a lot's architecture: walls, rooms, floors and the
// coverings on them, made on the grids and wall graph the lot is saved in.
// Levels are indices into the lot's grids (0 is the lowest, as in
// wall_line_level); points are tile corners in the lot's plan.
namespace lot_edit {

struct GridPoint {
    int x = 0, y = 0;
    bool operator==(const GridPoint&) const = default;
};

// The covering a new wall gets on both sides (the game's "blank" wallboard).
inline constexpr std::string_view kDefaultWallPattern = "blank";

// The prices Build mode charges (Simoleons): per wall segment, and the
// refund for taking one down. Coverings cost their catalog price per tile
// (floors) or per wall side (walls).
inline constexpr int kWallPrice = 70;

// Whether a wall can run from `a` to `b`: along a grid line, or at 45
// degrees, and not nowhere.
bool is_wall_run(GridPoint a, GridPoint b);
// The run the wall tool makes from `a` toward the mouse at `b`: straight
// along whichever of the eight directions is nearest, as far as `b` reaches.
GridPoint snap_run(GridPoint a, GridPoint b);
// The unit segments of a run (each one tile long, or one diagonal across a tile).
std::vector<std::pair<GridPoint, GridPoint>> run_segments(GridPoint a, GridPoint b);
// A rectangle's outline, corner to corner, as runs.
std::vector<std::pair<GridPoint, GridPoint>> room_outline(GridPoint a, GridPoint b);

// Whether `level` can be built on, and `p` lies on the lot.
bool on_lot(const LotArchitecture& arch, int level, GridPoint p);

// The tiles that can be built on: on the lot, and not the street or sidewalk
// the lot comes with (the ground level's road_* and sidewalk floors), nor the
// verge between them (ground the street and sidewalk cut off from the lot).
struct BuildableTiles {
    int width = 0, height = 0;
    std::vector<bool> ok;
    bool tile(int x, int y) const;
    // Whether a wall can stand between two neighbouring corners: no street or
    // sidewalk beside it, and lot on at least one side.
    bool segment(GridPoint a, GridPoint b) const;
};
// `level`: upstairs (over the ground level), a tile also needs holding up,
// within a tile of a wall on the floor below.
BuildableTiles buildable_tiles(const LotArchitecture& arch, int level = -1);
// Adds an empty floor level over the top one, a wall's height up; returns its
// index (-1 if the lot's grids can't take one).
int add_level(LotArchitecture& arch);
// One-off checks (each works out the whole lot's tiles).
bool buildable_tile(const LotArchitecture& arch, int x, int y);
// Whether a wall can stand between two neighbouring corners: no street or
// sidewalk beside it, and lot on at least one side.
bool buildable_segment(const LotArchitecture& arch, GridPoint a, GridPoint b);

// The wall line between two neighbouring corners on a level, or -1.
int find_wall(const LotArchitecture& arch, int level, GridPoint a, GridPoint b);

// What a wall edit did to the wall graph's lines: for each line before the
// edit, its index after it (-1 if it was taken down).
using LineMap = std::vector<int>;

// Puts up whole walls along a run; segments that already have a wall are
// left as they are, and so are those that can't be built (buildable_segment).
// Returns how many segments were built. New walls carry
// `pattern` (a wall map value) on both sides.
size_t add_walls(LotArchitecture& arch, int level, GridPoint a, GridPoint b, std::string_view pattern = kDefaultWallPattern);
// Takes down the whole walls along a run (fences, foundations, deck and
// pool sides and gables are left), and the corners no wall uses any more.
// `kept`, if given, says per line whether it must stay (a door or window is
// set in it). Returns how many segments came down.
size_t remove_walls(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map = nullptr,
    const std::vector<bool>* kept = nullptr);

// Fences: lines of the wall graph whose type is the fence's catalog GUID.
// Puts up a fence along a run where no wall or fence stands (and the tiles
// can be built on); returns how many segments were built.
size_t add_fence(LotArchitecture& arch, int level, GridPoint a, GridPoint b, uint32_t guid);
// Takes down the fences (of any style) along a run, as remove_walls does walls.
size_t remove_fences(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map = nullptr);

// Recomputes which room lies on each side of every wall line: tiles closed
// in by walls on a level make a room; 0 is outdoors (anything reaching the
// lot's edge). `room1_left` says which of a line's two rooms is on its left
// (looking from its start to its end); room1_convention() learns it from a lot.
void update_rooms(LotArchitecture& arch, bool room1_left = true);
// Whether the lot's lines keep the room on their left in room1: learned
// from the lot's own walls between a room and outdoors. True when it can't tell.
bool room1_convention(const LotArchitecture& arch);

// The room a point (tile middle, or just off a wall) lies in on a level, as
// update_rooms numbers them: 0 outdoors, -1 off the lot.
int room_at(const LotArchitecture& arch, int level, float x, float y);
// Every tile's room on a level at once, x-major (x * height + y): 0 where
// any part of the tile is outdoors. `width` and `height` are set to the lot's tiles.
std::vector<int> tile_rooms(const LotArchitecture& arch, int level, int& width, int& height);

// Floors: a covering (a floor map value: a catalog GUID in hex, or a
// pattern's name) on whole tiles. Empty `value` takes the floor up. The
// street and sidewalk are left as they are.
// Returns how many tiles changed.
size_t paint_floor(LotArchitecture& arch, int level, int x0, int y0, int x1, int y1, std::string_view value);
// Every tile of the room under (x, y), or just that tile outdoors.
size_t paint_floor_room(LotArchitecture& arch, int level, float x, float y, std::string_view value);
// The floor map value on a tile ("" for none).
std::string floor_at(const LotArchitecture& arch, int level, int x, int y);
// The floor the game lays by itself in a room closed in upstairs.
inline constexpr std::string_view kUpstairsFloor = "plywoodFoundation";
// Upstairs, as in the game, a room that new walls close in gets a floor
// where it has none: `before` is the level's tile_rooms from before the walls
// went up; tiles in `skip` (openings over stairs) stay open. Returns how
// many tiles were floored.
size_t floor_closed_rooms(LotArchitecture& arch, int level, const std::vector<int>& before, std::string_view value = kUpstairsFloor,
    const std::vector<GridPoint>& skip = {});

// Wall coverings: one side of a wall line (side 0 its left, 1 its right,
// looking from its start to its end). Returns whether anything changed.
bool paint_wall_side(LotArchitecture& arch, size_t line, int side, std::string_view value);
// Every wall side facing into the room that the given side of `line` faces
// (outdoors: every outward face of the walls joined to it). Returns how many changed.
size_t paint_wall_room(LotArchitecture& arch, size_t line, int side, std::string_view value);
// The wall map value on one side of a wall line ("" for none).
std::string wall_side_value(const LotArchitecture& arch, size_t line, int side);
// The side of a wall line seen from the point (x, y) in the lot's plan.
int wall_side_facing(const LotArchitecture& arch, size_t line, float x, float y);

// Levels the ground for what's built on it, as the game does: the corners
// (tile corners on `level`) are set to `height`. Returns how many changed.
size_t flatten(LotArchitecture& arch, int level, const std::vector<GridPoint>& corners, float height);
// Foundations and decks: platforms that lift the floor over the ground
// (deckfoundations.txt). The floor on them is the level over the ground,
// its corners kPlatformHeight up (the levels above follow), with their skirt
// (walls of type WallLayer::Foundation or WallLayer::Deck on the ground) round them.
inline constexpr float kPlatformHeight = 0.75f;
struct PlatformStyle {
    int32_t wall_type;      // the skirt's WallLayer type
    std::string_view wall;  // its covering
    std::string_view floor; // the floor on top
};
inline constexpr PlatformStyle kFoundation{WallLayer::Foundation, "foundationbrick", "plywoodFoundation"};
inline constexpr PlatformStyle kDeck{WallLayer::Deck, "deckredwood", "deckDarkRedwood"};
// Whether a tile stands on a foundation or deck.
bool platform_tile(const LotArchitecture& arch, int x, int y);
// Raises a foundation or deck over a rectangle of tiles (inclusive): every
// tile buildable ground with no wall on or in it and no platform yet. Its
// top is flat, kPlatformHeight over the highest ground under it; joined to
// platforms beside it, with no skirt between. Returns how many tiles it
// covers (0: nothing, or `why` says what's in the way).
size_t add_platform(LotArchitecture& arch, int x0, int y0, int x1, int y1, const PlatformStyle& style, std::string* why = nullptr);
// Takes the foundation or deck off the tiles of a rectangle that have
// nothing built on them; returns how many tiles came down.
size_t remove_platform(LotArchitecture& arch, int x0, int y0, int x1, int y1, std::string* why = nullptr);

// Steps up to a foundation or deck. A straight staircase on the ground at
// (x, y), climbing toward (dx, dy), whose next tile that way is a platform
// climbs only to it, as the game builds it: four steps, each kStepRise high,
// on its one tile.
inline constexpr float kStepRise = 0.1875f;
inline constexpr int kShortSteps = 4;
bool short_stairs_at(const LotArchitecture& arch, int level, int x, int y, int dx, int dy);

// Pools: tiles dug a level down into the ground, as the game keeps them: the
// pool's own floor on the level under the ground (a basement level is added
// when the lot has none), pool walls round it there, and no ground over it.
inline constexpr std::string_view kPoolFloor = "floor_poolroundedlipblue";
inline constexpr std::string_view kPoolWall = "wall_poolroundedlipblue";
bool pool_tile(const LotArchitecture& arch, int x, int y);
// Adds a level under all the others (the lot's levels keep their heights;
// their indices go up by one).
void add_basement(LotArchitecture& arch);
// Digs out the tiles x0..x1, y0..y1 (open, flat ground) as pool, joining
// any pool beside them. Returns the tiles dug, or 0 with `why`.
size_t add_pool(LotArchitecture& arch, int x0, int y0, int x1, int y1, std::string* why = nullptr);
// Fills in the pool tiles among them. Returns the tiles filled.
size_t remove_pool(LotArchitecture& arch, int x0, int y0, int x1, int y1);

// Terrain paints: a brush stroke through `points` (lot space, tiles) lays
// `texture` over the ground, full inside kPaintRadius of the line and fading
// out past it, over any other paint there; `erase` rubs every paint off
// instead, down to the lot's base ground. The first stroke starts from the
// lot's own paints (`own`). Returns the coverage points changed.
// `radius` is the brush's: kPaintRadius is the medium one.
inline constexpr float kPaintRadius = 1.0f, kPaintFade = 0.5f;
size_t paint_ground(LotArchitecture& arch, const GroundPaint& own, std::string_view texture, const std::vector<std::array<float, 2>>& points,
    bool erase, float radius = kPaintRadius);

// Roofs. The pitch new roofs get (RoofEntry::angle: rise per half tile).
inline constexpr float kRoofAngle = 0.5f;
// Puts a roof of `type` (RoofEntry::Type) over the rectangle between two
// corners, sitting on the walls of `level`: it starts on the level above
// (added if the lot has none). Gable walls go up along the rectangle's edges
// that stand on walls of `level`, covered as those walls are. `pattern` is
// the roof style (the lot's own, if it has roofs, wins: one style per lot).
bool add_roof(LotArchitecture& arch, int level, GridPoint a, GridPoint b, int32_t type, uint32_t pattern, float angle = kRoofAngle);
// Takes away the roofs on the walls of `level` that the rectangle touches,
// with the gable walls under them. Returns how many went.
size_t remove_roofs(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map = nullptr);
// Gives every roof on the lot the style `pattern`. Returns how many changed.
size_t set_roof_pattern(LotArchitecture& arch, uint32_t pattern);

// The terrain tools: how far one drag of Raise or Lower moves the ground.
inline constexpr float kTerrainStep = 0.25f;
// The ground's corners in the rectangle between two corners that the
// terrain tools may move: inside the lot (not its edge, which meets the
// neighborhood), not under walls, fences or floor, and not by the street.
std::vector<GridPoint> sculptable_corners(const LotArchitecture& arch, GridPoint a, GridPoint b);
// Moves the ground's corners up (or down) by `delta`. Returns how many moved.
size_t raise_ground(LotArchitecture& arch, const std::vector<GridPoint>& corners, float delta);
// Smooths the ground at the corners: each comes to the mean of itself and
// the four corners beside it. Returns how many moved.
size_t smooth_ground(LotArchitecture& arch, const std::vector<GridPoint>& corners);

// Ponds (the Water Tool). The lot's water levels as they now are: Build
// mode's, or else the lot's own (`own`, from LotGround; empty if it has none).
inline constexpr float kNoWater = -1000.0f;
std::vector<float> lot_water(const LotArchitecture& arch, const std::vector<float>& own);
// The pond the ground around `at` would hold: the corners it would cover,
// up to `level`, the height where the water would spill out (over the lot's
// edge, or onto something built). Empty, with `why`, when the ground there
// is built on or doesn't dip.
std::vector<GridPoint> pond_corners(const LotArchitecture& arch, GridPoint at, float* level = nullptr, std::string* why = nullptr);
// Fills that pond. Returns the corners it covers that were dry.
size_t fill_pond(LotArchitecture& arch, const std::vector<float>& own, GridPoint at, std::string* why = nullptr);
// The corners of the pond at `at` (or beside it), and drains it. Returns how many.
std::vector<GridPoint> pond_at(const LotArchitecture& arch, const std::vector<float>& own, GridPoint at);
size_t drain_pond(LotArchitecture& arch, const std::vector<float>& own, GridPoint at);
// The corners a run of walls, or a rectangle of floor tiles (inclusive), stands on.
std::vector<GridPoint> run_corners(GridPoint a, GridPoint b);
std::vector<GridPoint> tile_corners(int x0, int y0, int x1, int y1);
// The ground's height at a corner on a level (0 off the grid).
float corner_height(const LotArchitecture& arch, int level, GridPoint p);

// The string map id for a value, adding it if it isn't there yet.
uint16_t intern(StringMap& map, std::string_view value);

// Writes one 16-bit component of a grid cell.
void set_u16(Array3D& grid, int level, int x, int y, int component, uint16_t value);

} // namespace lot_edit

// Build mode's undo and redo: whole copies of the architecture before each
// change (a lot's grids are small), with the family's money then, up to
// `limit` of them.
class ArchitectureHistory {
public:
    explicit ArchitectureHistory(size_t limit = 64) : m_limit(limit) {}
    // Call before a change, with the architecture (and funds) as they are.
    void push(const LotArchitecture& before, int64_t funds = 0);
    bool can_undo() const { return !m_undo.empty(); }
    bool can_redo() const { return !m_redo.empty(); }
    // Swaps `current` (and `funds`) with the state before the last change
    // (or after the last undone one); false if there's none.
    bool undo(LotArchitecture& current, int64_t* funds = nullptr);
    bool redo(LotArchitecture& current, int64_t* funds = nullptr);
    void clear();

private:
    struct State {
        LotArchitecture arch;
        int64_t funds = 0;
    };
    size_t m_limit;
    std::vector<State> m_undo, m_redo;
};

} // namespace genie
