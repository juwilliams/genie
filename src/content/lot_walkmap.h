#pragma once

#include "content/lot_architecture.h"

#include <array>
#include <cstdint>
#include <set>
#include <string_view>
#include <tuple>
#include <vector>

namespace genie {

// Where Sims can walk on a lot, one tile grid per level (level indices count
// from the lot's lowest level, like the architecture grids). Tiles join
// their eight neighbours unless a wall or fence stands between them, or the
// tile has no floor, holds a pool or is taken by an object. Stairs join a
// tile at their foot to one at their head on the level above.
class LotWalkMap {
public:
    using Point = std::array<float, 2>; // lot space x, y

    // An object's footprint: a rectangle in the object's own space (Z up),
    // placed by `transform` (column-major, object to lot space).
    struct Footprint {
        float min[2] = {0, 0}, max[2] = {0, 0};
        float transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        bool walked_over = false; // flowers: walked through, but rather round
    };
    // A way through a wall: a door or gate between two neighbouring tiles, or
    // one across the middle of a tile, in a diagonal wall (both are that tile).
    struct Passage {
        float z = 0; // height of the door's floor
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    };
    // A staircase object. Modular pieces (a quarter tile each) in a line,
    // each a step above the last, make a flight. A straight staircase is a
    // whole flight: four tiles from the tile it stands on, climbing toward
    // its front (+Y turned by `yaw`) to the level above.
    struct StairPiece {
        float x = 0, y = 0, z = 0;
        bool straight = false;
        float yaw = 0; // radians, straight staircases only
    };
    // A point on a route. `climb` says the way from the previous point goes
    // up or down stairs, its height changing evenly; otherwise it follows the floor.
    struct Waypoint {
        float x = 0, y = 0, z = 0;
        int level = 0;
        bool climb = false;
    };
    // A flight of stairs: from the tile at its foot to the one at its head.
    struct Flight {
        int low_level = 0, low_x = 0, low_y = 0;
        int high_level = 0, high_x = 0, high_y = 0;
        Waypoint bottom, top; // where the steps start and end
    };

    LotWalkMap() = default;
    LotWalkMap(const LotArchitecture& arch, const std::vector<Footprint>& objects, const std::vector<Passage>& passages,
        const std::vector<StairPiece>& stairs = {});

    int width() const { return m_width; }
    int height() const { return m_height; }
    int levels() const { return m_levels; }
    int ground_level() const { return m_ground; }

    bool walkable(int level, int x, int y) const;
    // Whether it's a pool's water. Sims swim about in it, and get from there
    // to the ground (or back) only by a ladder or a diving board.
    bool water(int level, int x, int y) const;
    int water_tiles() const;
    // Whether a wall or fence stands between a tile and an orthogonal neighbour.
    bool wall_between(int level, int x, int y, int dx, int dy) const { return !open_edge(level, x, y, dx, dy); }
    // Whether a Sim can step from a tile to one of its eight neighbours.
    bool can_step(int level, int x, int y, int dx, int dy) const;
    // The level whose floor is at or just below height z at (x, y).
    int level_at(float x, float y, float z) const;
    // The floor's height on a level at (x, y), following sloped ground.
    float floor_height(int level, float x, float y) const;

    const std::vector<Flight>& flights() const { return m_flights; }

    // How far (x, y) is from the nearest wall or object on a level, up to
    // kBody: closer than that a Sim's shoulders go into it. 0 inside one.
    float clearance(int level, Point p) const;
    static constexpr float kBody = 0.3f;

    // A walkable route from `from` on one level to `to` on another (or the
    // same): points after `from`, ending at `to` or, when it can't be
    // reached, at the reachable point nearest it. Empty when there's nowhere to go.
    std::vector<Waypoint> find_path(int from_level, Point from, int to_level, Point to) const;

    // Whether an object (by its model's name) is walked through: the outdoor
    // flowers, which let people cross them (their object flag 0x10).
    static bool walked_over(std::string_view model);
    // The ways through the door or gate with the model `model`, at (x, y),
    // turned by `yaw`.
    static void add_passages(std::vector<Passage>& out, std::string_view model, float x, float y, float z, float yaw);

    // The tiles an object's footprint takes: those whose middle it covers,
    // and always the tile under its origin.
    static std::vector<std::array<int, 2>> covered_tiles(const Footprint& f);

private:
    bool open_edge(int level, int x, int y, int dx, int dy) const; // orthogonal neighbours only
    bool clear_line(int level, Point a, Point b) const;
    // What a Sim's body mustn't go through, beside the tiles it can't stand
    // on: a wall (or a door's side) from a to b, or an object's rectangle.
    struct Obstacle {
        std::array<Point, 4> corners{};
        int count = 0; // 2: a wall, 4: an object
    };
    void add_obstacle(int level, const Obstacle& o);
    void add_wall(int level, Point a, Point b) { add_obstacle(level, {{a, b}, 2}); }
    static float distance(const Obstacle& o, Point p);
    void add_flights(const std::vector<StairPiece>& stairs);
    size_t index(int level, int x, int y) const { return (static_cast<size_t>(level) * m_width + x) * m_height + y; }

    int m_width = 0, m_height = 0, m_levels = 0, m_ground = 0;
    enum : uint8_t { Blocked, Free, WalkedOver, Water };
    // What tile (x, y) is, Blocked off the lot; and whether a Sim gets about
    // on it, swimming or walking.
    uint8_t kind(int level, int x, int y) const;
    bool open_to(bool swimming, int level, int x, int y) const;
    std::vector<uint8_t> m_walkable;
    // Unit wall pieces: (level, 0 = along y at x / 1 = along x at y, x, y).
    std::set<std::tuple<int, int, int, int>> m_walls;
    Array3D m_heights; // copy of the elevation grid
    std::vector<Flight> m_flights;
    std::vector<Obstacle> m_obstacles;
    std::vector<std::vector<uint32_t>> m_near; // by tile: those within kBody of it
};

} // namespace genie
