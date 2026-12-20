#include "test_framework.h"
#include <cmath>
#include <cstring>

#include "content/dbpf.h"
#include "content/lot_editing.h"
#include "content/lot_roof.h"
#include "content/lot_terrain.h"
#include "content/lot_walkmap.h"

#include <cstdlib>
#include <filesystem>

using namespace genie;
using namespace genie::lot_edit;

namespace {

// An empty lot: `w` x `h` tiles, `levels` flat levels three units apart, no walls.
LotArchitecture empty_lot(int w, int h, int levels = 2)
{
    LotArchitecture arch;
    arch.floor_patterns.width = w;
    arch.floor_patterns.height = h;
    arch.floor_patterns.depth = levels;
    arch.floor_patterns.element_size = 8;
    arch.floor_patterns.data.assign(static_cast<size_t>(w * h * levels) * 8, 0);
    arch.elevation.width = w + 1;
    arch.elevation.height = h + 1;
    arch.elevation.depth = levels;
    arch.elevation.element_size = 4;
    arch.elevation.data.assign(static_cast<size_t>((w + 1) * (h + 1) * levels) * 4, 0);
    for (int l = 0; l < levels; ++l) {
        for (int x = 0; x <= w; ++x) {
            for (int y = 0; y <= h; ++y) {
                const float z = 3.0f * static_cast<float>(l);
                std::memcpy(arch.elevation.data.data() + ((static_cast<size_t>(l) * (w + 1) + x) * (h + 1) + y) * 4, &z, 4);
            }
        }
    }
    return arch;
}

size_t floored_tiles(const LotArchitecture& arch, int level)
{
    size_t n = 0;
    for (int x = 0; x < arch.floor_patterns.width; ++x) {
        for (int y = 0; y < arch.floor_patterns.height; ++y) n += floor_at(arch, level, x, y).empty() ? 0 : 1;
    }
    return n;
}

} // namespace

TEST_CASE("build: wall runs snap to the eight directions")
{
    CHECK((snap_run({2, 2}, {9, 3}) == GridPoint{9, 2}));
    CHECK((snap_run({2, 2}, {3, -5}) == GridPoint{2, -5}));
    CHECK((snap_run({0, 0}, {4, 5}) == GridPoint{5, 5}));
    CHECK((snap_run({0, 0}, {-3, 3}) == GridPoint{-3, 3}));
    CHECK(is_wall_run({0, 0}, {3, 3}));
    CHECK(!is_wall_run({0, 0}, {3, 2}));
    CHECK(!is_wall_run({1, 1}, {1, 1}));
    CHECK(run_segments({0, 0}, {3, 0}).size() == 3);
    CHECK(run_segments({3, 3}, {0, 0}).size() == 3);
    CHECK(run_segments({0, 0}, {2, 1}).empty());
    CHECK(room_outline({1, 1}, {4, 3}).size() == 4);
    CHECK(room_outline({1, 1}, {1, 3}).empty());
}

TEST_CASE("build: walls go up once, and come down with their corners")
{
    LotArchitecture arch = empty_lot(10, 10);
    CHECK(add_walls(arch, 0, {1, 1}, {5, 1}) == 4);
    CHECK(add_walls(arch, 0, {3, 1}, {6, 1}) == 1); // two of three were there
    CHECK(arch.wall_graph.lines.size() == 5);
    CHECK(arch.wall_graph.positions.size() == 6);
    CHECK(wall_line_type(arch, 0) == WallLayer::Normal);
    CHECK(wall_side_value(arch, 0, 0) == "blank");
    CHECK(wall_side_value(arch, 0, 1) == "blank");
    CHECK(find_wall(arch, 0, {2, 1}, {1, 1}) >= 0);
    CHECK(find_wall(arch, 1, {1, 1}, {2, 1}) < 0);
    // Off the lot, or a level that isn't there.
    CHECK(add_walls(arch, 0, {8, 0}, {12, 0}) == 0);
    CHECK(add_walls(arch, 5, {1, 1}, {2, 1}) == 0);

    LineMap map;
    CHECK(remove_walls(arch, 0, {2, 1}, {4, 1}, &map) == 2);
    CHECK(arch.wall_graph.lines.size() == 3);
    CHECK(map.size() == 5);
    CHECK(map[0] == 0 && map[1] == -1 && map[2] == -1 && map[3] == 1 && map[4] == 2);
    CHECK(arch.wall_graph.positions.size() == 5); // (3,1) is gone
    CHECK(arch.wall_layer.walls.size() == 3);
    // A wall that must stay (a door is set in it).
    std::vector<bool> kept(arch.wall_graph.lines.size(), true);
    CHECK(remove_walls(arch, 0, {1, 1}, {2, 1}, nullptr, &kept) == 0);
}

TEST_CASE("build: closed walls make rooms")
{
    LotArchitecture arch = empty_lot(10, 10);
    for (const auto& [a, b] : room_outline({2, 2}, {6, 5})) add_walls(arch, 0, a, b);
    update_rooms(arch);
    CHECK(arch.wall_graph.lines.size() == 14);
    const int inside = room_at(arch, 0, 3.5f, 3.5f);
    CHECK(inside > 0);
    CHECK(room_at(arch, 0, 1.5f, 1.5f) == 0);
    CHECK(room_at(arch, 0, 5.5f, 4.5f) == inside);
    CHECK(room_at(arch, 0, -1.0f, 1.0f) == -1);
    // Every line has the room on one side and outdoors on the other.
    for (const auto& l : arch.wall_graph.lines) CHECK((l.room1 == 0) != (l.room2 == 0));
    // A wall across splits it in two.
    add_walls(arch, 0, {4, 2}, {4, 5});
    update_rooms(arch);
    const int left = room_at(arch, 0, 2.5f, 3.5f), right = room_at(arch, 0, 5.5f, 3.5f);
    CHECK(left > 0 && right > 0 && left != right);
    // Opening one wall lets the outdoors in.
    remove_walls(arch, 0, {6, 3}, {6, 4});
    update_rooms(arch);
    CHECK(room_at(arch, 0, 5.5f, 3.5f) == 0);
    CHECK(room_at(arch, 0, 2.5f, 3.5f) > 0);
}

TEST_CASE("build: diagonal walls close rooms across tiles")
{
    LotArchitecture arch = empty_lot(10, 10);
    // A diamond: four diagonal runs.
    add_walls(arch, 0, {5, 1}, {8, 4});
    add_walls(arch, 0, {8, 4}, {5, 7});
    add_walls(arch, 0, {5, 7}, {2, 4});
    add_walls(arch, 0, {2, 4}, {5, 1});
    CHECK(arch.wall_graph.lines.size() == 12);
    update_rooms(arch);
    const int inside = room_at(arch, 0, 5.0f, 4.0f);
    CHECK(inside > 0);
    // Half of a cut tile is in, the other half out.
    CHECK(room_at(arch, 0, 5.6f, 1.8f) == inside); // below-right of (5,1)-(6,2), toward the middle
    CHECK(room_at(arch, 0, 5.1f, 1.7f) == inside);
    CHECK(room_at(arch, 0, 5.9f, 1.3f) == 0); // above-left, outside
    CHECK(room_at(arch, 0, 1.5f, 1.5f) == 0);
    // Painting the room's floor covers whole tiles inside and half tiles along the walls.
    CHECK(paint_floor_room(arch, 0, 5.0f, 4.0f, "6cc13e32") > 0);
    CHECK(!floor_at(arch, 0, 4, 3).empty());
    CHECK(floor_at(arch, 0, 1, 1).empty());
    // A cut tile: only its triangles inside are floored.
    int filled = 0;
    for (int k = 0; k < 4; ++k) filled += arch.floor_patterns.u16(0, 5, 1, k) ? 1 : 0;
    CHECK(filled == 2);
}

TEST_CASE("build: floors paint and come up")
{
    LotArchitecture arch = empty_lot(10, 10);
    CHECK(paint_floor(arch, 0, 1, 1, 3, 2, "6cc13e32") == 6);
    CHECK(paint_floor(arch, 0, 3, 2, 1, 1, "6cc13e32") == 0); // already so
    CHECK(floored_tiles(arch, 0) == 6);
    CHECK(floor_at(arch, 0, 2, 2) == "6cc13e32");
    CHECK(paint_floor(arch, 0, 2, 2, 2, 2, "acc25677") == 1);
    CHECK(floor_at(arch, 0, 2, 2) == "acc25677");
    CHECK(arch.floor_map.entries.size() == 2);
    CHECK(paint_floor(arch, 0, 1, 1, 1, 1, "") == 1);
    CHECK(floored_tiles(arch, 0) == 5);
    // Off the lot's edge it's clipped; another level is its own (held up
    // by a wall below).
    add_walls(arch, 0, {9, 7}, {9, 10});
    CHECK(paint_floor(arch, 1, 8, 8, 12, 12, "6cc13e32") == 4);
    CHECK(floored_tiles(arch, 0) == 5);
    // Floor ids start at 1: 0 means no floor.
    for (const auto& e : arch.floor_map.entries) CHECK(e.id != 0);
    // A room's floor stays inside it.
    LotArchitecture room = empty_lot(10, 10);
    for (const auto& [a, b] : room_outline({2, 2}, {5, 4})) add_walls(room, 0, a, b);
    CHECK(paint_floor_room(room, 0, 3.5f, 3.5f, "6cc13e32") == 6);
    CHECK(floored_tiles(room, 0) == 6);
    CHECK(paint_floor_room(room, 0, 0.5f, 0.5f, "6cc13e32") == 1); // outdoors: one tile
}

TEST_CASE("build: wall coverings paint a side or a room")
{
    LotArchitecture arch = empty_lot(10, 10);
    for (const auto& [a, b] : room_outline({2, 2}, {5, 4})) add_walls(arch, 0, a, b);
    update_rooms(arch);
    const int line = find_wall(arch, 0, {2, 2}, {3, 2});
    CHECK(line >= 0);
    // Seen from inside the room (y > 2).
    const int inner = wall_side_facing(arch, static_cast<size_t>(line), 2.5f, 3.0f);
    CHECK(inner != wall_side_facing(arch, static_cast<size_t>(line), 2.5f, 1.0f));
    CHECK(paint_wall_side(arch, static_cast<size_t>(line), inner, "4cde061f"));
    CHECK(!paint_wall_side(arch, static_cast<size_t>(line), inner, "4cde061f"));
    CHECK(wall_side_value(arch, static_cast<size_t>(line), inner) == "4cde061f");
    CHECK(wall_side_value(arch, static_cast<size_t>(line), 1 - inner) == "blank");
    // The whole room's inside: 10 wall sides, one already done.
    CHECK(paint_wall_room(arch, static_cast<size_t>(line), inner, "4cde061f") == 9);
    size_t inside = 0, outside = 0;
    for (size_t i = 0; i < arch.wall_graph.lines.size(); ++i) {
        for (int s = 0; s < 2; ++s) (wall_side_value(arch, i, s) == "4cde061f" ? inside : outside) += 1;
    }
    CHECK(inside == 10 && outside == 10);
    // Outdoors: the building's outside.
    CHECK(paint_wall_room(arch, static_cast<size_t>(line), 1 - inner, "ecea133f") == 10);
}

TEST_CASE("build: the ground is levelled under what's built")
{
    LotArchitecture arch = empty_lot(4, 4, 1);
    // A slope: each corner as high as its x.
    for (int x = 0; x <= 4; ++x) {
        for (int y = 0; y <= 4; ++y) {
            const float z = 0.1f * static_cast<float>(x);
            std::memcpy(arch.elevation.data.data() + (static_cast<size_t>(x) * 5 + y) * 4, &z, 4);
        }
    }
    const auto corners = run_corners({1, 1}, {4, 1});
    CHECK(corners.size() == 4);
    CHECK(flatten(arch, 0, corners, corner_height(arch, 0, {1, 1})) == 3);
    CHECK(std::abs(arch.elevation.f32(0, 4, 1) - 0.1f) < 1e-6f);
    CHECK(std::abs(arch.elevation.f32(0, 4, 2) - 0.4f) < 1e-6f); // off the run
    CHECK(tile_corners(0, 0, 1, 1).size() == 9);
    CHECK(flatten(arch, 0, tile_corners(2, 2, 3, 3), 0.0f) == 9);
    CHECK(flatten(arch, 0, {{9, 9}}, 0.0f) == 0); // off the lot
}

TEST_CASE("build: nothing is built on the street or sidewalk")
{
    LotArchitecture arch = empty_lot(10, 10, 2);
    // The lot's front row: sidewalk, then street.
    for (int x = 0; x < 10; ++x) {
        paint_floor(arch, 0, x, 1, x, 1, "sidewalk");
        paint_floor(arch, 0, x, 0, x, 0, "road_asphalt");
    }
    CHECK(!buildable_tile(arch, 3, 1));
    CHECK(buildable_tile(arch, 3, 2));
    CHECK(!buildable_segment(arch, {3, 2}, {4, 2})); // along the sidewalk's edge
    CHECK(buildable_segment(arch, {3, 3}, {4, 3}));
    CHECK(!buildable_segment(arch, {3, 1}, {4, 2})); // across a sidewalk tile
    CHECK(buildable_segment(arch, {0, 5}, {0, 6}));  // the lot's own edge
    CHECK(add_walls(arch, 0, {2, 0}, {2, 5}) == 3);  // only the part off the sidewalk
    CHECK(paint_floor(arch, 0, 0, 0, 9, 9, "6cc13e32") == 80);
    CHECK(floor_at(arch, 0, 5, 1) == "sidewalk");
    CHECK(paint_floor(arch, 0, 0, 0, 9, 9, "") == 80);
    CHECK(floor_at(arch, 0, 5, 0) == "road_asphalt");
    // Upper floors over the street can't be built either.
    CHECK(add_walls(arch, 1, {2, 0}, {2, 2}) == 0);
}

TEST_CASE("build: nothing is built on the verge beyond the sidewalk")
{
    LotArchitecture arch = empty_lot(10, 10, 2);
    // The front: street, a strip of grass, then the sidewalk.
    for (int x = 0; x < 10; ++x) {
        paint_floor(arch, 0, x, 2, x, 2, "sidewalk");
        paint_floor(arch, 0, x, 0, x, 0, "road_asphalt");
    }
    const BuildableTiles tiles = buildable_tiles(arch);
    CHECK(!tiles.tile(4, 1)); // the verge
    CHECK(!tiles.tile(4, 2));
    CHECK(tiles.tile(4, 3));
    CHECK(add_walls(arch, 0, {4, 0}, {4, 6}) == 3); // from the sidewalk's far edge in
    CHECK(paint_floor(arch, 0, 0, 0, 9, 9, "6cc13e32") == 70);
}

TEST_CASE("build: undo and redo")
{
    LotArchitecture arch = empty_lot(10, 10);
    ArchitectureHistory history;
    CHECK(!history.can_undo());
    int64_t funds = 1000;
    history.push(arch, funds);
    add_walls(arch, 0, {1, 1}, {4, 1});
    funds -= 3 * kWallPrice;
    history.push(arch, funds);
    paint_floor(arch, 0, 0, 0, 2, 2, "6cc13e32");
    funds -= 9;
    CHECK(history.undo(arch, &funds));
    CHECK(funds == 1000 - 3 * kWallPrice);
    CHECK(floored_tiles(arch, 0) == 0);
    CHECK(arch.wall_graph.lines.size() == 3);
    CHECK(history.undo(arch, &funds));
    CHECK(funds == 1000);
    CHECK(arch.wall_graph.lines.empty());
    CHECK(!history.undo(arch));
    CHECK(history.redo(arch, &funds));
    CHECK(funds == 1000 - 3 * kWallPrice);
    CHECK(arch.wall_graph.lines.size() == 3);
    // A new change drops what could be redone.
    history.push(arch);
    paint_floor(arch, 0, 5, 5, 5, 5, "6cc13e32");
    CHECK(!history.can_redo());
}

TEST_CASE("build: rooms on real lots are the floored insides")
{
    // Saved lots leave the wall graph's room numbers at 0 (the game works
    // them out as it loads); ours should find indoors where the floors are.
    const char* root = std::getenv("GENIE_GAME_DATA");
    if (!root) return;
    const std::filesystem::path lots = std::filesystem::path(root) / "TSData/Res/UserData/Neighborhoods/N001/Lots";
    if (!std::filesystem::exists(lots)) return;
    size_t sides = 0, floored_inside = 0, lots_read = 0;
    for (const auto& entry : std::filesystem::directory_iterator(lots)) {
        std::string error;
        auto package = DbpfPackage::open(entry.path(), error);
        auto arch = package ? LotArchitecture::load(*package, error) : std::nullopt;
        if (!arch || arch->wall_graph.lines.empty()) continue;
        ++lots_read;
        update_rooms(*arch, room1_convention(*arch));
        for (size_t i = 0; i < arch->wall_graph.lines.size(); ++i) {
            if (!is_lowerable_wall(*arch, i)) continue;
            const auto& line = arch->wall_graph.lines[i];
            if (line.room1 == 0 && line.room2 == 0) continue;
            const WallGraph::Position *a = nullptr, *b = nullptr;
            for (const auto& p : arch->wall_graph.positions) {
                if (p.id == line.from) a = &p;
                if (p.id == line.to) b = &p;
            }
            if (!a || !b) continue;
            const float dx = b->x - a->x, dy = b->y - a->y, mx = (a->x + b->x) / 2 + dx * 0.05f, my = (a->y + b->y) / 2 + dy * 0.05f;
            const int level = a->level - arch->base_floor;
            for (int s = 0; s < 2; ++s) {
                const int room = (s == 0) == room1_convention(*arch) ? line.room1 : line.room2;
                if (room == 0) continue;
                const float k = s == 0 ? 0.25f : -0.25f;
                ++sides;
                if (!floor_at(*arch, level, static_cast<int>(mx + dy * k), static_cast<int>(my - dx * k)).empty()) ++floored_inside;
            }
        }
    }
    std::printf("  rooms: %zu lots, %zu of %zu wall sides facing a room have floor on that side\n", lots_read, floored_inside, sides);
    CHECK(sides > 0);
    CHECK(floored_inside * 100 >= sides * 90);
}

TEST_CASE("build: a new floor level goes on top")
{
    LotArchitecture arch = empty_lot(6, 6, 1);
    CHECK(add_level(arch) == 1);
    CHECK(arch.elevation.depth == 2);
    CHECK(arch.floor_patterns.depth == 2);
    CHECK(std::abs(arch.elevation.f32(1, 3, 3) - 3.0f) < 1e-6f);
    CHECK(floored_tiles(arch, 1) == 0);
}

TEST_CASE("build: upstairs needs walls below to hold it up")
{
    LotArchitecture arch = empty_lot(10, 10, 2);
    // Nothing below: nothing upstairs.
    CHECK(add_walls(arch, 1, {2, 2}, {2, 5}) == 0);
    CHECK(paint_floor(arch, 1, 2, 2, 3, 3, "6cc13e32") == 0);
    // A room below holds up walls on it and floor within a tile of its walls.
    for (const auto& [a, b] : room_outline({2, 2}, {6, 6})) add_walls(arch, 0, a, b);
    CHECK(add_walls(arch, 1, {2, 2}, {2, 6}) == 4);
    CHECK(paint_floor(arch, 1, 2, 2, 5, 5, "6cc13e32") == 16);
    CHECK(paint_floor(arch, 1, 8, 8, 8, 8, "6cc13e32") == 0); // two tiles out
    const BuildableTiles up = buildable_tiles(arch, 1);
    CHECK(up.tile(7, 3));  // a tile out from the wall
    CHECK(!up.tile(8, 3)); // two tiles out
    CHECK(buildable_tiles(arch).tile(0, 3)); // the ground is all buildable
    // Floor can still come up anywhere.
    CHECK(paint_floor(arch, 1, 0, 0, 9, 9, "") == 16);
}

TEST_CASE("build: a room upstairs is a room")
{
    LotArchitecture arch = empty_lot(10, 10, 2);
    for (const auto& [a, b] : room_outline({2, 2}, {6, 6})) add_walls(arch, 0, a, b);
    for (const auto& [a, b] : room_outline({2, 2}, {6, 6})) add_walls(arch, 1, a, b);
    update_rooms(arch, room1_convention(arch));
    CHECK(room_at(arch, 1, 4.2f, 4.3f) != 0);
    CHECK(paint_floor_room(arch, 1, 4.2f, 4.3f, "6cc13e32") == 16);
}

TEST_CASE("build: a room closed in upstairs gets a floor")
{
    LotArchitecture arch = empty_lot(10, 10, 2);
    for (const auto& [a, b] : room_outline({2, 2}, {6, 6})) add_walls(arch, 0, a, b);
    int w = 0, h = 0;
    const std::vector<int> before = tile_rooms(arch, 1, w, h);
    for (const auto& [a, b] : room_outline({2, 2}, {6, 6})) add_walls(arch, 1, a, b);
    // The tiles over stairs stay open.
    CHECK(floor_closed_rooms(arch, 1, before, kUpstairsFloor, {{3, 3}}) == 15);
    CHECK(floor_at(arch, 1, 4, 4) == kUpstairsFloor);
    CHECK(floor_at(arch, 1, 3, 3).empty());
    CHECK(floor_at(arch, 1, 7, 7).empty());
    // On the ground the game leaves rooms bare.
    const std::vector<int> ground_before = tile_rooms(arch, 0, w, h);
    CHECK(floor_closed_rooms(arch, 0, std::vector<int>(ground_before.size(), 0)) == 0);
}

TEST_CASE("build: fences go up and come down apart from walls")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    const uint32_t picket = 755935495;
    CHECK(add_fence(arch, 0, {1, 1}, {1, 5}, picket) == 4);
    const int line = find_wall(arch, 0, {1, 2}, {1, 3});
    if (line < 0) { CHECK(line >= 0); return; }
    CHECK(static_cast<uint32_t>(wall_line_type(arch, static_cast<size_t>(line))) == picket);
    // A fence is no wall: no room, and the wall tools leave it.
    CHECK(add_walls(arch, 0, {1, 1}, {1, 5}) == 0);
    CHECK(remove_walls(arch, 0, {1, 1}, {1, 5}) == 0);
    CHECK(add_fence(arch, 0, {1, 5}, {5, 5}, 3974489029u) == 4); // GUIDs past int32 too
    CHECK(static_cast<uint32_t>(wall_line_type(arch, static_cast<size_t>(find_wall(arch, 0, {2, 5}, {3, 5})))) == 3974489029u);
    CHECK(remove_fences(arch, 0, {1, 1}, {1, 3}) == 2);
    CHECK(arch.wall_graph.lines.size() == 6);
}

TEST_CASE("build: the terrain tools move the open ground")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    add_walls(arch, 0, {4, 4}, {4, 6});
    paint_floor(arch, 0, 6, 6, 6, 6, "6cc13e32");
    const auto corners = sculptable_corners(arch, {0, 0}, {10, 10});
    // Not the lot's edge, the wall's corners, nor the floored tile's.
    CHECK(corners.size() == 81 - 3 - 4);
    CHECK(raise_ground(arch, sculptable_corners(arch, {2, 2}, {3, 3}), kTerrainStep) == 4);
    CHECK(std::abs(corner_height(arch, 0, {2, 3}) - kTerrainStep) < 1e-6f);
    CHECK(corner_height(arch, 0, {4, 4}) == 0.0f);
    CHECK(flatten(arch, 0, sculptable_corners(arch, {1, 1}, {3, 3}), 0.0f) == 4);
}

TEST_CASE("build: roofs sit on the walls, with gables under them")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    for (const auto& [a, b] : room_outline({2, 2}, {5, 8})) add_walls(arch, 0, a, b);
    CHECK(add_roof(arch, 0, {2, 2}, {5, 8}, RoofEntry::LongGable, 0x0CDCC049));
    if (arch.roofs.size() != 1) { CHECK(arch.roofs.size() == 1); return; }
    CHECK(arch.elevation.depth == 2); // the roof's level was added
    CHECK(arch.roofs[0].level_from == 1);
    // Gables round the walls, a level up.
    size_t gables = 0;
    for (size_t l = 0; l < arch.wall_graph.lines.size(); ++l) {
        if (wall_line_type(arch, l) == WallLayer::Roof) {
            ++gables;
            CHECK(wall_line_level(arch, l) == 1);
        }
    }
    CHECK(gables == 18);
    // The roof over the room is higher in the middle than at its edges.
    const RoofCollection roofs(arch.roofs, arch.elevation, arch.base_floor);
    const float edge = roofs.height_at(2.0f, 5.0f, 1, -1.0f), middle = roofs.height_at(3.5f, 5.0f, 1, -1.0f);
    CHECK(edge >= 3.0f);
    CHECK(middle > edge);
    CHECK(set_roof_pattern(arch, 1234) == 1);
    CHECK(remove_roofs(arch, 0, {3, 3}, {3, 3}) == 1);
    CHECK(arch.roofs.empty());
    for (size_t l = 0; l < arch.wall_graph.lines.size(); ++l) CHECK(wall_line_type(arch, l) != WallLayer::Roof);
}

TEST_CASE("build: a roof's edge bands face out, so the eaves are closed")
{
    // The renderer draws the trim and edge bands one-sided, so a band facing
    // into the roof would leave a gap showing the roof's underside.
    LotArchitecture arch = empty_lot(10, 10, 1);
    for (const auto& [a, b] : room_outline({2, 2}, {5, 8})) add_walls(arch, 0, a, b);
    for (RoofEntry::Type type : {RoofEntry::LongGable, RoofEntry::Hip}) {
        arch.roofs.clear();
        CHECK(add_roof(arch, 0, {2, 2}, {5, 8}, type, 0x0CDCC049));
        const RoofCollection roofs(arch.roofs, arch.elevation, arch.base_floor);
        LotMesh top{"top", {}, {}}, edges{"edges", {}, {}}, trim{"trim", {}, {}}, under{"under", {}, {}};
        roofs.build(top, edges, trim, under);
        for (const LotMesh* m : {&edges, &trim}) {
            CHECK(!m->indices.empty());
            size_t outward = 0, inward = 0;
            for (size_t i = 0; i + 2 < m->indices.size(); i += 3) {
                float cx = 0, cy = 0;
                for (int k = 0; k < 3; ++k) {
                    cx += m->vertices[m->indices[i + k] * 8] / 3;
                    cy += m->vertices[m->indices[i + k] * 8 + 1] / 3;
                }
                if (cx > 2 && cx < 5 && cy > 2 && cy < 8) continue; // ridges, over the room
                const float* v = &m->vertices[m->indices[i] * 8];
                const float d = v[3] * (cx - 3.5f) + v[4] * (cy - 5.0f);
                if (d > 0.25f) ++outward;
                else if (d < -0.25f) ++inward;
            }
            CHECK(outward > 0);
            CHECK(inward == 0);
        }
    }
}

TEST_CASE("build: a cut-away wall's covering stays level where it rises to a corner")
{
    // Bottom-anchored wallpaper on a lowered wall: v = 1 - height / wall height
    // at every corner of the faces, also where the cut slopes up to a corner.
    LotArchitecture arch = empty_lot(20, 20, 2);
    for (const auto& [a, b] : room_outline({4, 4}, {9, 12})) add_walls(arch, 0, a, b);
    update_rooms(arch);
    const std::vector<WallHeights> heights = cutaway_heights(arch, -30, -30);
    size_t sloped = 0;
    for (const WallHeights& h : heights) sloped += h.from != h.to && (h.from > 0 || h.to > 0);
    CHECK(sloped > 0);
    const auto meshes = build_walls(arch, [](const std::string& s) { return s; }, {}, nullptr,
        [&](size_t l) { return l < heights.size() ? heights[l] : WallHeights{}; });
    size_t off = 0, faces = 0;
    for (const LotMesh& m : meshes) {
        for (size_t i = 0; i + 8 <= m.vertices.size(); i += 8) {
            if (std::abs(m.vertices[i + 5]) > 0.5f) continue; // tops
            ++faces;
            const float z = m.vertices[i + 2] - arch.elevation.f32(0, 0, 0), v = m.vertices[i + 7];
            if (std::abs((1 - v) * kWallHeight - z) > 0.01f) ++off;
        }
    }
    CHECK(faces > 0);
    CHECK(off == 0);
}

TEST_CASE("build: a roof upstairs sits on the upper walls")
{
    LotArchitecture arch = empty_lot(12, 12, 2);
    for (const auto& [a, b] : room_outline({3, 2}, {6, 11})) add_walls(arch, 0, a, b);
    for (const auto& [a, b] : room_outline({3, 2}, {6, 11})) add_walls(arch, 1, a, b);
    CHECK(add_roof(arch, 1, {3, 2}, {6, 11}, RoofEntry::LongGable, 0x0CDCC049));
    const RoofCollection roofs(arch.roofs, arch.elevation, arch.base_floor);
    for (float x : {3.0f, 4.5f, 6.0f}) {
        for (float y : {2.0f, 5.5f, 11.0f}) {
            const float h = roofs.height_at(x, y, 2, -1.0f);
            CHECK(h >= 6.0f);
        }
    }
}

TEST_CASE("build: foundations lift the floor, with a skirt round them")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    std::string why;
    CHECK(add_platform(arch, 2, 2, 4, 3, kFoundation, &why) == 6);
    CHECK(arch.elevation.depth == 2);
    CHECK(platform_tile(arch, 3, 3));
    CHECK(!platform_tile(arch, 5, 3));
    CHECK(std::abs(arch.elevation.f32(1, 3, 3) - kPlatformHeight) < 1e-6f);
    CHECK(floor_at(arch, 1, 2, 2) == kFoundation.floor);
    // Ten skirt segments round a 3 x 2 block, on the ground.
    CHECK(arch.wall_graph.lines.size() == 10);
    CHECK(wall_line_type(arch, 0) == WallLayer::Foundation);
    // Building on it: walls and floor on the level it lifts.
    CHECK(add_walls(arch, 1, {2, 2}, {4, 2}) == 2);
    CHECK(buildable_tiles(arch, 1).tile(4, 3));
    // Nothing goes over walls, or on it twice.
    CHECK(add_platform(arch, 4, 3, 6, 6, kDeck, &why) == 0);
    // A deck beside it joins it: no skirt between.
    CHECK(add_platform(arch, 5, 2, 6, 3, kDeck, &why) == 4);
    CHECK(find_wall(arch, 0, {5, 2}, {5, 4}) < 0);
    CHECK(find_wall(arch, 0, {5, 2}, {5, 3}) < 0);
    CHECK(wall_line_type(arch, static_cast<size_t>(find_wall(arch, 0, {7, 2}, {7, 3}))) == WallLayer::Deck);
    // Taking the deck off puts the foundation's side back; under walls it stays.
    CHECK(remove_platform(arch, 5, 2, 6, 3) == 4);
    CHECK(find_wall(arch, 0, {5, 2}, {5, 3}) >= 0);
    CHECK(remove_platform(arch, 2, 2, 4, 3, &why) == 3);
    CHECK(!why.empty());
    CHECK(platform_tile(arch, 2, 2));
    CHECK(!platform_tile(arch, 4, 3));
    CHECK(std::abs(arch.elevation.f32(1, 7, 3) - 3.0f) < 1e-6f);
    // The ground under it doesn't move.
    CHECK(sculptable_corners(arch, {3, 3}, {3, 3}).empty());
}

TEST_CASE("build: pools are dug a level down, walled round and filled with water")
{
    LotArchitecture arch = empty_lot(12, 12, 1);
    CHECK(add_walls(arch, 0, {1, 1}, {1, 4}) == 3);
    std::string why;
    // The lot had no level under the ground: one is added, and the wall keeps its place.
    CHECK(add_pool(arch, 3, 3, 5, 4, &why) == 6);
    CHECK(arch.base_floor == -1);
    CHECK(arch.elevation.depth == 2);
    CHECK(std::abs(arch.elevation.f32(0, 4, 4) + 3.0f) < 1e-6f);
    CHECK(find_wall(arch, 1, {1, 1}, {1, 2}) >= 0);
    CHECK(pool_tile(arch, 3, 3) && pool_tile(arch, 5, 4) && !pool_tile(arch, 6, 4));
    auto pool_walls = [&] {
        size_t n = 0;
        for (size_t i = 0; i < arch.wall_graph.lines.size(); ++i) n += wall_line_type(arch, i) == WallLayer::Pool && wall_line_level(arch, i) == 0;
        return n;
    };
    CHECK(pool_walls() == 10);
    // Dug beside it, it joins: one pool, walled round the outside.
    CHECK(add_pool(arch, 6, 3, 6, 4) == 2);
    CHECK(pool_walls() == 12);
    CHECK(remove_pool(arch, 6, 0, 6, 9) == 2);
    CHECK(pool_walls() == 10);
    // Nothing is built over it, the ground round it holds, and it has water.
    CHECK(!buildable_tiles(arch, 1).tile(4, 3));
    CHECK(sculptable_corners(arch, {4, 4}, {4, 4}).empty());
    CHECK(!build_water(arch, LotGround{}).indices.empty());
    // Not across walls; sloping ground is levelled for it.
    CHECK(add_pool(arch, 0, 2, 2, 2, &why) == 0);
    CHECK(!why.empty());
    CHECK(raise_ground(arch, {{9, 9}}, 0.5f) == 1);
    CHECK(add_pool(arch, 8, 8, 9, 9, &why) == 4);
    CHECK(std::abs(corner_height(arch, 1, {9, 9})) < 1e-6f);
}

TEST_CASE("build: terrain paint brushes a ground cover on, and rubs it off")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    GroundPaint own;
    own.textures = {"terrain-grass-a-paint"};
    own.mask_width = own.mask_height = 41;
    own.masks.assign(1, std::vector<uint8_t>(41 * 41, 255)); // all grass
    auto at = [&](size_t paint, float x, float y) {
        return arch.painted->masks[paint][static_cast<size_t>(std::lround(y * 4)) * 41 + static_cast<size_t>(std::lround(x * 4))];
    };
    CHECK(paint_ground(arch, own, "terrain-cover-b-paint", {{{3, 5}}, {{6, 5}}}, false) > 0);
    CHECK(arch.painted.has_value());
    if (!arch.painted) return;
    CHECK(arch.painted->textures.size() == 2);
    // Dirt along the stroke, over the grass, which is gone there.
    CHECK(at(1, 4.5f, 5) == 255 && at(0, 4.5f, 5) == 0);
    // Faded at its edge, and none beyond.
    CHECK(at(1, 4.5f, 6.25f) > 0 && at(1, 4.5f, 6.25f) < 255);
    CHECK(at(1, 4.5f, 7) == 0 && at(0, 4.5f, 7) == 255);
    // Rubbing off leaves the base ground.
    CHECK(paint_ground(arch, own, "", {{{4.5f, 5}}}, true) > 0);
    CHECK(at(1, 4.5f, 5) == 0 && at(0, 4.5f, 5) == 0);
    CHECK(arch.painted->textures.size() == 2);
}

TEST_CASE("build: the terrain brush's size sets how wide paint goes on")
{
    LotArchitecture small = empty_lot(10, 10, 1), large = small;
    GroundPaint own;
    own.mask_width = own.mask_height = 41;
    const std::vector<std::array<float, 2>> stroke{{{3, 5}}, {{6, 5}}};
    const size_t narrow = paint_ground(small, own, "terrain-cover-b-paint", stroke, false, kPaintRadius / 2);
    const size_t wide = paint_ground(large, own, "terrain-cover-b-paint", stroke, false, kPaintRadius * 2);
    CHECK(narrow > 0);
    CHECK(wide > 2 * narrow);
    // Full two tiles out from the large brush's stroke; nothing there from the small one's.
    CHECK(large.painted->masks[0][static_cast<size_t>(7 * 4) * 41 + 4 * 4 + 2] == 255);
    CHECK(small.painted->masks[0][static_cast<size_t>(7 * 4) * 41 + 4 * 4 + 2] == 0);
}

TEST_CASE("build: smoothing evens out the bumps in the ground")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    CHECK(raise_ground(arch, {{5, 5}}, 1.0f) == 1);
    CHECK(smooth_ground(arch, sculptable_corners(arch, {4, 4}, {6, 6})) == 5);
    CHECK(std::abs(corner_height(arch, 0, {5, 5}) - 0.2f) < 1e-5f);
    CHECK(std::abs(corner_height(arch, 0, {5, 4}) - 0.2f) < 1e-5f);
    CHECK(corner_height(arch, 0, {4, 4}) == 0.0f);
    // Flat ground stays as it is.
    LotArchitecture flat = empty_lot(10, 10, 1);
    CHECK(smooth_ground(flat, sculptable_corners(flat, {0, 0}, {10, 10})) == 0);
}

TEST_CASE("build: the Water Tool fills a dip with a pond, and drains it")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    std::string why;
    // Flat ground holds no water.
    CHECK(pond_corners(arch, {5, 5}, nullptr, &why).empty());
    CHECK(!why.empty());
    // A dip two corners wide, one deeper corner in it.
    CHECK(raise_ground(arch, {{4, 5}, {5, 5}}, -0.5f) == 2);
    CHECK(raise_ground(arch, {{5, 5}}, -0.25f) == 1);
    float level = 0;
    const auto corners = pond_corners(arch, {5, 5}, &level);
    CHECK(corners.size() == 2);
    CHECK(std::abs(level) < 1e-6f); // up to the ground round it
    const std::vector<float> own; // the lot has no water of its own
    CHECK(fill_pond(arch, own, {5, 5}) == 2);
    CHECK(arch.water.has_value());
    const size_t w = static_cast<size_t>(arch.elevation.width);
    CHECK(std::abs((*arch.water)[5 * w + 5]) < 1e-6f);
    CHECK((*arch.water)[1 * w + 1] == kNoWater);
    // The water lies over the dip.
    LotGround ground;
    CHECK(!build_water(arch, ground).indices.empty());
    // Filling it again changes nothing.
    CHECK(fill_pond(arch, own, {4, 5}, &why) == 0);
    CHECK(pond_at(arch, own, {4, 5}).size() == 2);
    CHECK(drain_pond(arch, own, {5, 5}) == 2);
    CHECK(pond_at(arch, own, {5, 5}).empty());
    CHECK(build_water(arch, ground).indices.empty());
}

TEST_CASE("build: stairs up to a foundation are a short flight Sims climb")
{
    LotArchitecture arch = empty_lot(10, 10, 1);
    CHECK(add_platform(arch, 4, 4, 6, 6, kFoundation) == 9);
    // Climbing +x from tile (3, 5) to the foundation's edge.
    CHECK(short_stairs_at(arch, 0, 3, 5, 1, 0));
    CHECK(!short_stairs_at(arch, 0, 2, 5, 1, 0)); // not against it
    CHECK(!short_stairs_at(arch, 0, 3, 5, -1, 0)); // facing away
    CHECK(!short_stairs_at(arch, 1, 3, 5, 1, 0));  // only from the ground
    // Four steps on that tile, as the game lays them, join the ground to it.
    std::vector<LotWalkMap::StairPiece> steps;
    for (int k = 0; k < kShortSteps; ++k) steps.push_back({3.0f + 0.25f * static_cast<float>(k), 5.5f, kStepRise * static_cast<float>(k), false, 0});
    const LotWalkMap walk(arch, {}, {}, steps);
    CHECK(walk.flights().size() == 1);
    if (walk.flights().empty()) return;
    const auto& f = walk.flights()[0];
    CHECK(f.low_level == 0 && f.low_x == 2 && f.low_y == 5);
    CHECK(f.high_level == 1 && f.high_x == 4 && f.high_y == 5);
}
