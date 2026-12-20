#include "content/lot_editing.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numeric>
#include <queue>
#include <set>
#include <array>
#include <unordered_map>

namespace genie::lot_edit {
namespace {

constexpr float kEps = 1e-3f;

int sign(int v) { return (v > 0) - (v < 0); }

// Walls that close rooms in: whole walls and the gables under roofs.
bool divides_rooms(int32_t type) { return type == WallLayer::Normal || type == WallLayer::Roof; }

int find_position(const WallGraph& g, int level_id, float x, float y)
{
    for (size_t i = 0; i < g.positions.size(); ++i) {
        const auto& p = g.positions[i];
        if (p.level == level_id && std::abs(p.x - x) < kEps && std::abs(p.y - y) < kEps) return static_cast<int>(i);
    }
    return -1;
}

const WallGraph::Position* position_by_id(const WallGraph& g, int32_t id)
{
    for (const auto& p : g.positions) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

int32_t line_type(const LotArchitecture& arch, const WallGraph::Line& line)
{
    auto it = arch.wall_layer.walls.find(line.layer);
    return it == arch.wall_layer.walls.end() ? WallLayer::ThinFence : it->second.type;
}

// Tiles split by both diagonals into four triangles, each against one edge:
// 0 the low-y edge, 1 the high-x edge, 2 the high-y edge, 3 the low-x edge.
struct TriangleGrid {
    int width = 0, height = 0;
    std::vector<int> component; // per triangle: room number (0 outdoors)
    size_t index(int x, int y, int t) const { return (static_cast<size_t>(x) * static_cast<size_t>(height) + static_cast<size_t>(y)) * 4 + static_cast<size_t>(t); }
};

// The triangle holding (x, y), or false off the grid.
bool triangle_at(int width, int height, float x, float y, int& tx, int& ty, int& t)
{
    if (x < 0 || y < 0) return false;
    tx = static_cast<int>(std::floor(x));
    ty = static_cast<int>(std::floor(y));
    if (tx >= width || ty >= height) return false;
    const float fx = x - static_cast<float>(tx) - 0.5f, fy = y - static_cast<float>(ty) - 0.5f;
    if (std::abs(fx) > std::abs(fy)) t = fx > 0 ? 1 : 3;
    else t = fy > 0 ? 2 : 0;
    return true;
}

TriangleGrid compute_rooms(const LotArchitecture& arch, int level)
{
    TriangleGrid grid;
    grid.width = arch.floor_patterns.width;
    grid.height = arch.floor_patterns.height;
    const int w = grid.width, h = grid.height;
    if (w <= 0 || h <= 0) return grid;
    // Walls on this level: tile edges (x-edges: (x, y)-(x+1, y); y-edges:
    // (x, y)-(x, y+1)) and diagonals across tiles.
    std::vector<uint8_t> x_edge(static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1), 0);
    std::vector<uint8_t> y_edge(x_edge.size(), 0);
    std::vector<uint8_t> diag(static_cast<size_t>(w) * static_cast<size_t>(h), 0); // bit 1: (x,y)-(x+1,y+1); bit 2: (x+1,y)-(x,y+1)
    auto corner = [&](int x, int y) { return static_cast<size_t>(x) * static_cast<size_t>(h + 1) + static_cast<size_t>(y); };
    const WallGraph& g = arch.wall_graph;
    for (const auto& line : g.lines) {
        if (!divides_rooms(line_type(arch, line))) continue;
        const auto* a = position_by_id(g, line.from);
        const auto* b = position_by_id(g, line.to);
        if (!a || !b || a->level - arch.base_floor != level) continue;
        const int ax = static_cast<int>(std::lround(a->x)), ay = static_cast<int>(std::lround(a->y));
        const int bx = static_cast<int>(std::lround(b->x)), by = static_cast<int>(std::lround(b->y));
        const int x0 = std::min(ax, bx), y0 = std::min(ay, by);
        if (x0 < 0 || y0 < 0 || std::max(ax, bx) > w || std::max(ay, by) > h) continue;
        if (ay == by && std::abs(ax - bx) == 1) x_edge[corner(x0, ay)] = 1;
        else if (ax == bx && std::abs(ay - by) == 1) y_edge[corner(ax, y0)] = 1;
        else if (std::abs(ax - bx) == 1 && std::abs(ay - by) == 1 && x0 < w && y0 < h) {
            const bool rising = (bx - ax) == (by - ay);
            diag[static_cast<size_t>(x0) * static_cast<size_t>(h) + static_cast<size_t>(y0)] |= rising ? 1 : 2;
        }
    }

    grid.component.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, -1);
    int next = 1;
    std::vector<std::array<int, 3>> stack;
    for (int sx = 0; sx < w; ++sx) {
        for (int sy = 0; sy < h; ++sy) {
            for (int st = 0; st < 4; ++st) {
                if (grid.component[grid.index(sx, sy, st)] >= 0) continue;
                const int id = next++;
                bool outdoors = false;
                std::vector<size_t> members;
                stack.push_back({sx, sy, st});
                grid.component[grid.index(sx, sy, st)] = id;
                while (!stack.empty()) {
                    const auto [x, y, t] = stack.back();
                    stack.pop_back();
                    members.push_back(grid.index(x, y, t));
                    auto visit = [&](int nx, int ny, int nt) {
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                            outdoors = true;
                            return;
                        }
                        int& c = grid.component[grid.index(nx, ny, nt)];
                        if (c >= 0) return;
                        c = id;
                        stack.push_back({nx, ny, nt});
                    };
                    const uint8_t d = diag[static_cast<size_t>(x) * static_cast<size_t>(h) + static_cast<size_t>(y)];
                    // Within the tile: neighbouring triangles share half a diagonal.
                    // 0-1 and 2-3 share the (x+1,y)-(x,y+1) diagonal; 1-2 and 3-0 the other.
                    if (!(d & 2)) {
                        if (t == 0) visit(x, y, 1);
                        if (t == 1) visit(x, y, 0);
                        if (t == 2) visit(x, y, 3);
                        if (t == 3) visit(x, y, 2);
                    }
                    if (!(d & 1)) {
                        if (t == 1) visit(x, y, 2);
                        if (t == 2) visit(x, y, 1);
                        if (t == 3) visit(x, y, 0);
                        if (t == 0) visit(x, y, 3);
                    }
                    // Across the tile's edge.
                    switch (t) {
                    case 0:
                        if (!x_edge[corner(x, y)]) visit(x, y - 1, 2);
                        break;
                    case 2:
                        if (!x_edge[corner(x, y + 1)]) visit(x, y + 1, 0);
                        break;
                    case 1:
                        if (!y_edge[corner(x + 1, y)]) visit(x + 1, y, 3);
                        break;
                    case 3:
                        if (!y_edge[corner(x, y)]) visit(x - 1, y, 1);
                        break;
                    }
                }
                if (outdoors) {
                    for (size_t m : members) grid.component[m] = 0;
                    --next;
                }
            }
        }
    }
    return grid;
}

// Points just off a line's middle on its left and right (left is (dy, -dx)
// as in build_walls), nudged along it so a diagonal's side falls clearly in
// one triangle.
bool side_points(const LotArchitecture& arch, const WallGraph::Line& line, float& lx, float& ly, float& rx, float& ry, int& level)
{
    const auto* a = position_by_id(arch.wall_graph, line.from);
    const auto* b = position_by_id(arch.wall_graph, line.to);
    if (!a || !b) return false;
    float dx = b->x - a->x, dy = b->y - a->y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0) return false;
    dx /= len, dy /= len;
    const float mx = (a->x + b->x) / 2 + dx * 0.05f, my = (a->y + b->y) / 2 + dy * 0.05f;
    lx = mx + dy * 0.25f, ly = my - dx * 0.25f;
    rx = mx - dy * 0.25f, ry = my + dx * 0.25f;
    level = a->level - arch.base_floor;
    return true;
}

int room_in(const TriangleGrid& grid, float x, float y)
{
    int tx = 0, ty = 0, t = 0;
    if (!triangle_at(grid.width, grid.height, x, y, tx, ty, t)) return 0;
    return grid.component[grid.index(tx, ty, t)];
}

int32_t next_position_id(const WallGraph& g)
{
    int32_t id = 0;
    for (const auto& p : g.positions) id = std::max(id, p.id);
    return id + 1;
}

int32_t next_layer_id(const LotArchitecture& arch)
{
    int32_t id = 0;
    for (const auto& [k, e] : arch.wall_layer.walls) id = std::max(id, k);
    for (const auto& l : arch.wall_graph.lines) id = std::max(id, l.layer);
    return id + 1;
}

// The corner's position index, made if it isn't there.
int corner_position(LotArchitecture& arch, int level, GridPoint p)
{
    WallGraph& g = arch.wall_graph;
    const int level_id = level + arch.base_floor;
    const int found = find_position(g, level_id, static_cast<float>(p.x), static_cast<float>(p.y));
    if (found >= 0) return found;
    WallGraph::Position pos;
    pos.id = next_position_id(g);
    pos.x = static_cast<float>(p.x);
    pos.y = static_cast<float>(p.y);
    pos.level = level_id;
    g.positions.push_back(pos);
    return static_cast<int>(g.positions.size() - 1);
}

} // namespace

bool is_wall_run(GridPoint a, GridPoint b)
{
    const int dx = std::abs(b.x - a.x), dy = std::abs(b.y - a.y);
    return (dx || dy) && (dx == 0 || dy == 0 || dx == dy);
}

GridPoint snap_run(GridPoint a, GridPoint b)
{
    const int dx = b.x - a.x, dy = b.y - a.y;
    const int ax = std::abs(dx), ay = std::abs(dy);
    // Within 22.5 degrees of an axis: along it; otherwise the diagonal.
    if (ay * 5 <= ax * 2) return {b.x, a.y};
    if (ax * 5 <= ay * 2) return {a.x, b.y};
    const int n = (ax + ay + 1) / 2;
    return {a.x + sign(dx) * n, a.y + sign(dy) * n};
}

std::vector<std::pair<GridPoint, GridPoint>> run_segments(GridPoint a, GridPoint b)
{
    std::vector<std::pair<GridPoint, GridPoint>> out;
    if (!is_wall_run(a, b)) return out;
    const int sx = sign(b.x - a.x), sy = sign(b.y - a.y);
    GridPoint p = a;
    while (!(p == b)) {
        const GridPoint q{p.x + sx, p.y + sy};
        out.emplace_back(p, q);
        p = q;
    }
    return out;
}

std::vector<std::pair<GridPoint, GridPoint>> room_outline(GridPoint a, GridPoint b)
{
    if (a.x == b.x || a.y == b.y) return {};
    const GridPoint c{b.x, a.y}, d{a.x, b.y};
    return {{a, c}, {c, b}, {b, d}, {d, a}};
}

bool on_lot(const LotArchitecture& arch, int level, GridPoint p)
{
    return level >= 0 && level < arch.elevation.depth && p.x >= 0 && p.y >= 0 && p.x < arch.elevation.width && p.y < arch.elevation.height;
}

namespace {
bool street_tile(const LotArchitecture& arch, int x, int y)
{
    const std::string ground = floor_at(arch, std::max(0, -arch.base_floor), x, y);
    return ground.starts_with("road") || ground == "sidewalk";
}
} // namespace

BuildableTiles buildable_tiles(const LotArchitecture& arch, int level)
{
    const int ground = std::max(0, -arch.base_floor);
    if (level > ground) {
        // Upstairs, as in the game, what's built needs holding up: a tile
        // within a tile of a wall on the floor below.
        BuildableTiles out = buildable_tiles(arch, ground);
        std::vector<bool> held(out.ok.size(), false);
        auto hold = [&](int x, int y) {
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dy = -1; dy <= 1; ++dy) {
                    const int tx = x + dx, ty = y + dy;
                    if (tx >= 0 && ty >= 0 && tx < out.width && ty < out.height) held[static_cast<size_t>(ty) * static_cast<size_t>(out.width) + static_cast<size_t>(tx)] = true;
                }
            }
        };
        const WallGraph& g = arch.wall_graph;
        std::unordered_map<int32_t, const WallGraph::Position*> at;
        for (const auto& pos : g.positions) at[pos.id] = &pos;
        for (size_t i = 0; i < g.lines.size(); ++i) {
            if (wall_line_type(arch, i) != WallLayer::Normal) continue;
            auto a = at.find(g.lines[i].from), b = at.find(g.lines[i].to);
            if (a == at.end() || b == at.end() || a->second->level - arch.base_floor != level - 1) continue;
            // The tiles on both sides of the wall.
            const int x0 = static_cast<int>(std::floor(std::min(a->second->x, b->second->x)));
            const int y0 = static_cast<int>(std::floor(std::min(a->second->y, b->second->y)));
            if (a->second->y == b->second->y) hold(x0, y0 - 1), hold(x0, y0);
            else if (a->second->x == b->second->x) hold(x0 - 1, y0), hold(x0, y0);
            else hold(x0, y0);
        }
        // Over the ground, foundations and decks hold up what's on them.
        if (level == ground + 1) {
            for (int y = 0; y < out.height; ++y) {
                for (int x = 0; x < out.width; ++x) {
                    if (platform_tile(arch, x, y)) hold(x, y);
                }
            }
        }
        for (size_t i = 0; i < out.ok.size(); ++i) out.ok[i] = out.ok[i] && held[i];
        return out;
    }
    // The street and sidewalk, and the verge cut off beyond them: of the lot's
    // ground away from the street, only the biggest stretch (the lot proper)
    // is built on.
    BuildableTiles out;
    const Array3D& pat = arch.floor_patterns;
    out.width = std::max(0, pat.width);
    out.height = std::max(0, pat.height);
    const size_t n = static_cast<size_t>(out.width) * static_cast<size_t>(out.height);
    std::vector<int> part(n, -1);
    auto at = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(out.width) + static_cast<size_t>(x); };
    int best = -1;
    size_t best_size = 0;
    int parts = 0;
    std::vector<std::pair<int, int>> stack;
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            if (part[at(x, y)] != -1) continue;
            if (street_tile(arch, x, y)) {
                part[at(x, y)] = -2;
                continue;
            }
            const int id = parts++;
            size_t size = 0;
            part[at(x, y)] = id;
            stack.assign(1, {x, y});
            while (!stack.empty()) {
                const auto [cx, cy] = stack.back();
                stack.pop_back();
                ++size;
                for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= out.width || ny >= out.height || part[at(nx, ny)] != -1) continue;
                    if (street_tile(arch, nx, ny)) {
                        part[at(nx, ny)] = -2;
                        continue;
                    }
                    part[at(nx, ny)] = id;
                    stack.emplace_back(nx, ny);
                }
            }
            if (size > best_size) {
                best_size = size;
                best = id;
            }
        }
    }
    out.ok.resize(n);
    for (size_t i = 0; i < n; ++i) out.ok[i] = best >= 0 && part[i] == best;
    // Nothing is built over a pool's water (floor can always come up).
    if (ground > 0 && level == ground) {
        for (int y = 0; y < out.height; ++y) {
            for (int x = 0; x < out.width; ++x) {
                if (pool_tile(arch, x, y)) out.ok[at(x, y)] = false;
            }
        }
    }
    return out;
}

bool BuildableTiles::tile(int x, int y) const
{
    return x >= 0 && y >= 0 && x < width && y < height && ok[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
}

bool BuildableTiles::segment(GridPoint a, GridPoint b) const
{
    auto on_grid = [&](int x, int y) { return x >= 0 && y >= 0 && x < width && y < height; };
    std::vector<std::pair<int, int>> beside;
    const int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    if (a.y == b.y) beside = {{x0, a.y - 1}, {x0, a.y}};
    else if (a.x == b.x) beside = {{a.x - 1, y0}, {a.x, y0}};
    else beside = {{x0, y0}};
    bool any = false;
    for (const auto& [x, y] : beside) {
        if (!on_grid(x, y)) continue;
        if (!tile(x, y)) return false;
        any = true;
    }
    return any;
}

bool buildable_tile(const LotArchitecture& arch, int x, int y)
{
    return buildable_tiles(arch).tile(x, y);
}

bool buildable_segment(const LotArchitecture& arch, GridPoint a, GridPoint b)
{
    return buildable_tiles(arch).segment(a, b);
}

int find_wall(const LotArchitecture& arch, int level, GridPoint a, GridPoint b)
{
    const WallGraph& g = arch.wall_graph;
    const int level_id = level + arch.base_floor;
    const int pa = find_position(g, level_id, static_cast<float>(a.x), static_cast<float>(a.y));
    const int pb = find_position(g, level_id, static_cast<float>(b.x), static_cast<float>(b.y));
    if (pa < 0 || pb < 0) return -1;
    const int32_t ia = g.positions[static_cast<size_t>(pa)].id, ib = g.positions[static_cast<size_t>(pb)].id;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        const auto& l = g.lines[i];
        if ((l.from == ia && l.to == ib) || (l.from == ib && l.to == ia)) return static_cast<int>(i);
    }
    return -1;
}

size_t add_walls(LotArchitecture& arch, int level, GridPoint a, GridPoint b, std::string_view pattern)
{
    if (!on_lot(arch, level, a) || !on_lot(arch, level, b)) return 0;
    size_t built = 0;
    const uint16_t covering = intern(arch.wall_map, pattern);
    const BuildableTiles buildable = buildable_tiles(arch, level);
    for (const auto& [p, q] : run_segments(a, b)) {
        if (find_wall(arch, level, p, q) >= 0 || !buildable.segment(p, q)) continue;
        const int pa = corner_position(arch, level, p);
        const int pb = corner_position(arch, level, q);
        WallGraph::Line line;
        line.layer = next_layer_id(arch);
        line.from = arch.wall_graph.positions[static_cast<size_t>(pa)].id;
        line.to = arch.wall_graph.positions[static_cast<size_t>(pb)].id;
        arch.wall_graph.lines.push_back(line);
        WallLayer::Entry e;
        e.id = line.layer;
        e.type = WallLayer::Normal;
        e.pattern1 = e.pattern2 = covering;
        arch.wall_layer.walls[e.id] = e;
        ++built;
    }
    if (built > 0) arch.walls_error.clear();
    return built;
}

size_t add_fence(LotArchitecture& arch, int level, GridPoint a, GridPoint b, uint32_t guid)
{
    if (guid <= 255 || !on_lot(arch, level, a) || !on_lot(arch, level, b)) return 0;
    size_t built = 0;
    const BuildableTiles buildable = buildable_tiles(arch, level);
    for (const auto& [p, q] : run_segments(a, b)) {
        if (find_wall(arch, level, p, q) >= 0 || !buildable.segment(p, q)) continue;
        const int pa = corner_position(arch, level, p);
        const int pb = corner_position(arch, level, q);
        WallGraph::Line line;
        line.layer = next_layer_id(arch);
        line.from = arch.wall_graph.positions[static_cast<size_t>(pa)].id;
        line.to = arch.wall_graph.positions[static_cast<size_t>(pb)].id;
        arch.wall_graph.lines.push_back(line);
        WallLayer::Entry e;
        e.id = line.layer;
        e.type = static_cast<int32_t>(guid);
        arch.wall_layer.walls[e.id] = e;
        ++built;
    }
    if (built > 0) arch.walls_error.clear();
    return built;
}

namespace {

size_t remove_lines(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map, const std::vector<bool>* kept, bool fences);

} // namespace

size_t remove_fences(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map)
{
    return remove_lines(arch, level, a, b, map, nullptr, true);
}

size_t remove_walls(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map, const std::vector<bool>* kept)
{
    return remove_lines(arch, level, a, b, map, kept, false);
}

namespace {

size_t remove_lines(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map, const std::vector<bool>* kept, bool fences)
{
    WallGraph& g = arch.wall_graph;
    std::vector<bool> gone(g.lines.size(), false);
    size_t removed = 0;
    for (const auto& [p, q] : run_segments(a, b)) {
        const int line = find_wall(arch, level, p, q);
        if (line < 0 || gone[static_cast<size_t>(line)]) continue;
        const uint32_t type = static_cast<uint32_t>(line_type(arch, g.lines[static_cast<size_t>(line)]));
        if (fences ? type <= 255 : type != WallLayer::Normal) continue;
        if (kept && static_cast<size_t>(line) < kept->size() && (*kept)[static_cast<size_t>(line)]) continue;
        gone[static_cast<size_t>(line)] = true;
        ++removed;
    }
    if (map) map->assign(g.lines.size(), -1);
    std::vector<WallGraph::Line> lines;
    lines.reserve(g.lines.size() - removed);
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (gone[i]) {
            arch.wall_layer.walls.erase(g.lines[i].layer);
            continue;
        }
        if (map) (*map)[i] = static_cast<int>(lines.size());
        lines.push_back(g.lines[i]);
    }
    g.lines = std::move(lines);
    if (removed > 0) {
        // Corners no line uses any more.
        std::unordered_map<int32_t, int> used;
        for (const auto& l : g.lines) {
            ++used[l.from];
            ++used[l.to];
        }
        std::erase_if(g.positions, [&](const WallGraph::Position& p) { return !used.contains(p.id); });
    }
    return removed;
}

} // namespace

void update_rooms(LotArchitecture& arch, bool room1_left)
{
    WallGraph& g = arch.wall_graph;
    std::unordered_map<int, TriangleGrid> grids;
    int offset = 0; // room numbers are kept apart between levels
    std::vector<int> level_order;
    for (const auto& line : g.lines) {
        float lx, ly, rx, ry;
        int level = 0;
        if (!side_points(arch, line, lx, ly, rx, ry, level)) continue;
        if (!grids.contains(level)) level_order.push_back(level);
        grids.try_emplace(level, TriangleGrid{});
    }
    std::sort(level_order.begin(), level_order.end());
    std::unordered_map<int, int> level_offset;
    for (int level : level_order) {
        TriangleGrid& grid = grids[level];
        grid = compute_rooms(arch, level);
        level_offset[level] = offset;
        int most = 0;
        for (int c : grid.component) most = std::max(most, c);
        offset += most;
    }
    for (auto& line : g.lines) {
        float lx, ly, rx, ry;
        int level = 0;
        if (!side_points(arch, line, lx, ly, rx, ry, level)) continue;
        const TriangleGrid& grid = grids[level];
        int left = room_in(grid, lx, ly), right = room_in(grid, rx, ry);
        if (left > 0) left += level_offset[level];
        if (right > 0) right += level_offset[level];
        line.room1 = room1_left ? left : right;
        line.room2 = room1_left ? right : left;
    }
}

bool room1_convention(const LotArchitecture& arch)
{
    int left_first = 0, right_first = 0;
    std::unordered_map<int, TriangleGrid> grids;
    for (const auto& line : arch.wall_graph.lines) {
        if ((line.room1 == 0) == (line.room2 == 0)) continue;
        float lx, ly, rx, ry;
        int level = 0;
        if (!side_points(arch, line, lx, ly, rx, ry, level)) continue;
        auto it = grids.find(level);
        if (it == grids.end()) it = grids.emplace(level, compute_rooms(arch, level)).first;
        const bool left_in = room_in(it->second, lx, ly) != 0, right_in = room_in(it->second, rx, ry) != 0;
        if (left_in == right_in) continue;
        ((line.room1 != 0) == left_in ? left_first : right_first) += 1;
    }
    return left_first >= right_first;
}

int room_at(const LotArchitecture& arch, int level, float x, float y)
{
    const TriangleGrid grid = compute_rooms(arch, level);
    int tx = 0, ty = 0, t = 0;
    if (!triangle_at(grid.width, grid.height, x, y, tx, ty, t)) return -1;
    return grid.component[grid.index(tx, ty, t)];
}

std::vector<int> tile_rooms(const LotArchitecture& arch, int level, int& width, int& height)
{
    const TriangleGrid grid = compute_rooms(arch, level);
    width = grid.width;
    height = grid.height;
    std::vector<int> out(static_cast<size_t>(std::max(0, width)) * static_cast<size_t>(std::max(0, height)), 0);
    if (grid.component.size() < out.size() * 4) return out;
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            int room = -1;
            for (int t = 0; t < 4; ++t) {
                const int c = grid.component[grid.index(x, y, t)];
                if (c == 0 || room < 0) room = c;
                if (room == 0) break;
            }
            out[static_cast<size_t>(x) * static_cast<size_t>(height) + static_cast<size_t>(y)] = std::max(0, room);
        }
    }
    return out;
}

size_t floor_closed_rooms(LotArchitecture& arch, int level, const std::vector<int>& before, std::string_view value,
    const std::vector<GridPoint>& skip)
{
    if (level <= std::max(0, -arch.base_floor)) return 0;
    int width = 0, height = 0;
    const std::vector<int> after = tile_rooms(arch, level, width, height);
    if (after.size() != before.size()) return 0;
    const BuildableTiles ok = buildable_tiles(arch, level);
    size_t floored = 0;
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            const size_t i = static_cast<size_t>(x) * static_cast<size_t>(height) + static_cast<size_t>(y);
            if (after[i] <= 0 || before[i] > 0 || !ok.tile(x, y) || !floor_at(arch, level, x, y).empty()) continue;
            if (std::find(skip.begin(), skip.end(), GridPoint{x, y}) != skip.end()) continue;
            floored += paint_floor(arch, level, x, y, x, y, value);
        }
    }
    return floored;
}

size_t flatten(LotArchitecture& arch, int level, const std::vector<GridPoint>& corners, float height)
{
    Array3D& e = arch.elevation;
    size_t changed = 0;
    for (const GridPoint& p : corners) {
        if (level < 0 || level >= e.depth || p.x < 0 || p.y < 0 || p.x >= e.width || p.y >= e.height) continue;
        if (std::abs(e.f32(level, p.x, p.y) - height) < 1e-5f) continue;
        const size_t offset = ((static_cast<size_t>(level) * static_cast<size_t>(e.width) + static_cast<size_t>(p.x)) * static_cast<size_t>(e.height) +
                                  static_cast<size_t>(p.y)) * e.element_size;
        if (offset + 4 > e.data.size()) continue;
        std::memcpy(e.data.data() + offset, &height, 4);
        ++changed;
    }
    return changed;
}

std::vector<GridPoint> run_corners(GridPoint a, GridPoint b)
{
    std::vector<GridPoint> out{a};
    for (const auto& [p, q] : run_segments(a, b)) out.push_back(q);
    return out;
}

std::vector<GridPoint> tile_corners(int x0, int y0, int x1, int y1)
{
    std::vector<GridPoint> out;
    for (int x = std::min(x0, x1); x <= std::max(x0, x1) + 1; ++x) {
        for (int y = std::min(y0, y1); y <= std::max(y0, y1) + 1; ++y) out.push_back({x, y});
    }
    return out;
}

float corner_height(const LotArchitecture& arch, int level, GridPoint p) { return arch.elevation.f32(level, p.x, p.y); }

namespace {

bool is_platform_wall(int32_t type)
{
    return type == WallLayer::Foundation || type == WallLayer::Deck || type == WallLayer::DeckInvis || type == WallLayer::Deck2 || type == WallLayer::Deck3;
}

void set_corner(Array3D& e, int level, int x, int y, float h)
{
    const size_t offset = ((static_cast<size_t>(level) * static_cast<size_t>(e.width) + static_cast<size_t>(x)) * static_cast<size_t>(e.height) +
                              static_cast<size_t>(y)) * e.element_size;
    if (offset + 4 <= e.data.size()) std::memcpy(e.data.data() + offset, &h, 4);
}

// The lines of the wall graph on a level, by the tile edge they run along.
int platform_line(const LotArchitecture& arch, int level, GridPoint a, GridPoint b)
{
    const int line = find_wall(arch, level, a, b);
    return line >= 0 && is_platform_wall(wall_line_type(arch, static_cast<size_t>(line))) ? line : -1;
}

// Every layer over the ground at a corner: the floor a platform's height
// up (or a wall's, with none), and a wall's height between the rest.
void lift_corner(Array3D& e, int ground, int x, int y, float base, bool platform)
{
    float h = base + (platform ? kPlatformHeight : kWallHeight);
    for (int l = ground + 1; l < e.depth; ++l) {
        set_corner(e, l, x, y, h);
        h += kWallHeight;
    }
}

// The four edges of a tile: its corners, and the tile across each.
struct TileEdge {
    GridPoint a, b;
    int nx, ny;
};
std::array<TileEdge, 4> tile_edges(int x, int y)
{
    return {TileEdge{{x, y}, {x + 1, y}, x, y - 1}, TileEdge{{x + 1, y}, {x + 1, y + 1}, x + 1, y},
        TileEdge{{x, y + 1}, {x + 1, y + 1}, x, y + 1}, TileEdge{{x, y}, {x, y + 1}, x - 1, y}};
}

void remove_line(LotArchitecture& arch, int line)
{
    WallGraph& g = arch.wall_graph;
    arch.wall_layer.walls.erase(g.lines[static_cast<size_t>(line)].layer);
    g.lines.erase(g.lines.begin() + line);
    std::unordered_map<int32_t, int> used;
    for (const auto& l : g.lines) {
        ++used[l.from];
        ++used[l.to];
    }
    std::erase_if(g.positions, [&](const WallGraph::Position& p) { return !used.contains(p.id); });
}

void add_skirt(LotArchitecture& arch, int ground, GridPoint a, GridPoint b, int32_t type, std::string_view covering)
{
    if (find_wall(arch, ground, a, b) >= 0) return;
    const int pa = corner_position(arch, ground, a);
    const int pb = corner_position(arch, ground, b);
    WallGraph::Line line;
    line.layer = next_layer_id(arch);
    line.from = arch.wall_graph.positions[static_cast<size_t>(pa)].id;
    line.to = arch.wall_graph.positions[static_cast<size_t>(pb)].id;
    arch.wall_graph.lines.push_back(line);
    WallLayer::Entry w;
    w.id = line.layer;
    w.type = type;
    w.pattern1 = w.pattern2 = intern(arch.wall_map, covering);
    arch.wall_layer.walls[w.id] = w;
}

} // namespace

bool platform_tile(const LotArchitecture& arch, int x, int y)
{
    const Array3D& e = arch.elevation;
    const int ground = std::max(0, -arch.base_floor);
    if (ground + 1 >= e.depth || x < 0 || y < 0 || x + 1 >= e.width || y + 1 >= e.height) return false;
    for (int cx = x; cx <= x + 1; ++cx) {
        for (int cy = y; cy <= y + 1; ++cy) {
            if (e.f32(ground + 1, cx, cy) - e.f32(ground, cx, cy) > kWallHeight / 2) return false;
        }
    }
    return true;
}

size_t add_platform(LotArchitecture& arch, int x0, int y0, int x1, int y1, const PlatformStyle& style, std::string* why)
{
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    const int ground = std::max(0, -arch.base_floor);
    auto fail = [&](const char* reason) {
        if (why) *why = reason;
        return size_t{0};
    };
    const BuildableTiles tiles = buildable_tiles(arch, ground);
    if (x0 < 0 || y0 < 0 || x1 >= tiles.width || y1 >= tiles.height) return fail("it's off the lot");
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (platform_tile(arch, x, y)) return fail("there's a foundation or deck there already");
            if (!tiles.tile(x, y)) return fail("it can't go on the street or sidewalk");
            if (!floor_at(arch, ground, x, y).empty()) return fail("there's floor there");
        }
    }
    // No wall (other than another platform's skirt) on or in it.
    const WallGraph& g = arch.wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> at;
    for (const auto& p : g.positions) at[p.id] = &p;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        const int level = wall_line_level(arch, i);
        if (level != ground && level != ground + 1) continue;
        if (level == ground && is_platform_wall(wall_line_type(arch, i))) continue;
        auto a = at.find(g.lines[i].from), b = at.find(g.lines[i].to);
        if (a == at.end() || b == at.end()) continue;
        for (const auto* p : {a->second, b->second}) {
            if (p->x >= static_cast<float>(x0) && p->x <= static_cast<float>(x1 + 1) && p->y >= static_cast<float>(y0) &&
                p->y <= static_cast<float>(y1 + 1)) {
                return fail("walls are in the way");
            }
        }
    }
    // The level it lifts the floor to.
    while (arch.elevation.depth <= ground + 1) {
        if (add_level(arch) < 0) return fail("the lot can't take another level");
    }
    Array3D& e = arch.elevation;
    float base = -1e9f;
    for (int x = x0; x <= x1 + 1; ++x) {
        for (int y = y0; y <= y1 + 1; ++y) base = std::max(base, e.f32(ground, x, y));
    }
    // Next to another platform, the same height as it.
    for (int x = x0 - 1; x <= x1 + 1; ++x) {
        for (int y = y0 - 1; y <= y1 + 1; ++y) {
            if ((x >= x0 && x <= x1 && y >= y0 && y <= y1) || !platform_tile(arch, x, y)) continue;
            base = e.f32(ground + 1, x, y) - kPlatformHeight;
        }
    }
    for (int x = x0; x <= x1 + 1; ++x) {
        for (int y = y0; y <= y1 + 1; ++y) lift_corner(e, ground, x, y, base, true);
    }
    // The skirt round its edge, none where it meets another platform.
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            for (const TileEdge& edge : tile_edges(x, y)) {
                const bool inside = edge.nx >= x0 && edge.nx <= x1 && edge.ny >= y0 && edge.ny <= y1;
                if (inside) continue;
                if (platform_tile(arch, edge.nx, edge.ny)) {
                    const int line = platform_line(arch, ground, edge.a, edge.b);
                    if (line >= 0) remove_line(arch, line);
                } else {
                    add_skirt(arch, ground, edge.a, edge.b, style.wall_type, style.wall);
                }
            }
        }
    }
    paint_floor(arch, ground + 1, x0, y0, x1, y1, style.floor);
    arch.walls_error.clear();
    return static_cast<size_t>((x1 - x0 + 1) * (y1 - y0 + 1));
}

bool short_stairs_at(const LotArchitecture& arch, int level, int x, int y, int dx, int dy)
{
    return level == std::max(0, -arch.base_floor) && platform_tile(arch, x + dx, y + dy) && !platform_tile(arch, x, y);
}

bool pool_tile(const LotArchitecture& arch, int x, int y)
{
    const int ground = std::max(0, -arch.base_floor);
    return ground > 0 && floor_at(arch, ground - 1, x, y) == kPoolFloor;
}

void add_basement(LotArchitecture& arch)
{
    Array3D& e = arch.elevation;
    Array3D& pat = arch.floor_patterns;
    if (e.depth <= 0 || e.element_size != 4) return;
    const size_t layer = static_cast<size_t>(e.width) * static_cast<size_t>(e.height) * e.element_size;
    // A wall's height under the lowest floor.
    std::vector<uint8_t> below(e.data.begin(), e.data.begin() + static_cast<std::ptrdiff_t>(layer));
    for (size_t i = 0; i + 4 <= below.size(); i += 4) {
        float h = 0;
        std::memcpy(&h, &below[i], 4);
        h -= kWallHeight;
        std::memcpy(&below[i], &h, 4);
    }
    e.data.insert(e.data.begin(), below.begin(), below.end());
    ++e.depth;
    if (pat.depth > 0) {
        const size_t floor_layer = static_cast<size_t>(pat.width) * static_cast<size_t>(pat.height) * pat.element_size;
        pat.data.insert(pat.data.begin(), floor_layer, 0);
        ++pat.depth;
    }
    --arch.base_floor;
    --arch.wall_graph.base_floor;
    arch.wall_graph.floors = std::max(arch.wall_graph.floors, e.depth);
}

namespace {

// The pool walls round every pool tile, made again: on the level under the
// ground, along each edge between pool and not.
void wall_pools(LotArchitecture& arch)
{
    const int ground = std::max(0, -arch.base_floor);
    if (ground == 0) return;
    for (int i = static_cast<int>(arch.wall_graph.lines.size()) - 1; i >= 0; --i) {
        if (wall_line_type(arch, static_cast<size_t>(i)) == WallLayer::Pool && wall_line_level(arch, static_cast<size_t>(i)) == ground - 1) {
            remove_line(arch, i);
        }
    }
    const Array3D& pat = arch.floor_patterns;
    for (int x = 0; x < pat.width; ++x) {
        for (int y = 0; y < pat.height; ++y) {
            if (!pool_tile(arch, x, y)) continue;
            for (const TileEdge& edge : tile_edges(x, y)) {
                if (!pool_tile(arch, edge.nx, edge.ny)) add_skirt(arch, ground - 1, edge.a, edge.b, WallLayer::Pool, kPoolWall);
            }
        }
    }
}

} // namespace

size_t add_pool(LotArchitecture& arch, int x0, int y0, int x1, int y1, std::string* why)
{
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    auto fail = [&](const char* reason) {
        if (why) *why = reason;
        return size_t{0};
    };
    int ground = std::max(0, -arch.base_floor);
    const BuildableTiles tiles = buildable_tiles(arch, ground);
    if (x0 < 0 || y0 < 0 || x1 >= tiles.width || y1 >= tiles.height) return fail("it's off the lot");
    size_t dug = 0;
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (pool_tile(arch, x, y)) continue;
            ++dug;
            if (platform_tile(arch, x, y)) return fail("there's a foundation or deck there");
            if (!tiles.tile(x, y)) return fail("it can't go on the street or sidewalk");
            if (!floor_at(arch, ground, x, y).empty()) return fail("there's floor there");
            if (ground > 0 && !floor_at(arch, ground - 1, x, y).empty()) return fail("there's a basement under it");
        }
    }
    if (dug == 0) return fail("it's pool already");
    // The ground round it is levelled, as the game does, unless something
    // holds it (walls and floors at its corners, the lot's edge).
    const float h = corner_height(arch, ground, {x0, y0});
    std::vector<GridPoint> uneven;
    for (int x = x0; x <= x1 + 1; ++x) {
        for (int y = y0; y <= y1 + 1; ++y) {
            if (std::abs(corner_height(arch, ground, {x, y}) - h) > 0.01f) uneven.push_back({x, y});
        }
    }
    if (!uneven.empty()) {
        const auto free = sculptable_corners(arch, {x0, y0}, {x1 + 1, y1 + 1});
        for (const GridPoint& c : uneven) {
            if (std::none_of(free.begin(), free.end(), [&](const GridPoint& f) { return f.x == c.x && f.y == c.y; })) {
                return fail("the ground there is held up by what's built round it");
            }
        }
    }
    // Nothing built across it on the ground.
    const WallGraph& g = arch.wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> at;
    for (const auto& p : g.positions) at[p.id] = &p;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (wall_line_level(arch, i) != ground) continue;
        const auto a = at.find(g.lines[i].from), b = at.find(g.lines[i].to);
        if (a == at.end() || b == at.end()) continue;
        // A line crossing the rectangle's inside (not just its rim).
        const float mx = (a->second->x + b->second->x) / 2, my = (a->second->y + b->second->y) / 2;
        const bool inside_x = mx > static_cast<float>(x0) && mx < static_cast<float>(x1 + 1);
        const bool inside_y = my > static_cast<float>(y0) && my < static_cast<float>(y1 + 1);
        const bool on_x = mx >= static_cast<float>(x0) && mx <= static_cast<float>(x1 + 1);
        const bool on_y = my >= static_cast<float>(y0) && my <= static_cast<float>(y1 + 1);
        if ((inside_x && on_y) || (inside_y && on_x)) return fail("walls or fences are in the way");
    }
    if (!uneven.empty()) flatten(arch, ground, uneven, h);
    if (ground == 0) {
        add_basement(arch);
        ground = 1;
    }
    paint_floor(arch, ground - 1, x0, y0, x1, y1, kPoolFloor);
    wall_pools(arch);
    return dug;
}

size_t remove_pool(LotArchitecture& arch, int x0, int y0, int x1, int y1)
{
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    const int ground = std::max(0, -arch.base_floor);
    size_t filled = 0;
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (!pool_tile(arch, x, y)) continue;
            filled += paint_floor(arch, ground - 1, x, y, x, y, "");
        }
    }
    if (filled > 0) wall_pools(arch);
    return filled;
}

size_t paint_ground(LotArchitecture& arch, const GroundPaint& own, std::string_view texture, const std::vector<std::array<float, 2>>& points,
    bool erase, float radius)
{
    if (!arch.painted) arch.painted = own;
    GroundPaint& g = *arch.painted;
    if (g.mask_width <= 0 || g.mask_height <= 0 || points.empty()) return 0;
    const size_t size = static_cast<size_t>(g.mask_width) * static_cast<size_t>(g.mask_height);
    for (auto& m : g.masks) m.resize(size, 0);
    g.masks.resize(g.textures.size(), std::vector<uint8_t>(size, 0));
    // The paint's own mask, added after the others (so it shows over them)
    // the first time it's used.
    size_t mine = g.textures.size();
    if (!erase) {
        for (size_t i = 0; i < g.textures.size(); ++i) {
            if (g.textures[i] == texture) mine = i;
        }
        if (mine == g.textures.size()) {
            g.textures.emplace_back(texture);
            g.masks.emplace_back(size, 0);
        }
    }
    // How far each coverage point is from the stroke, in tiles.
    auto distance = [&](float px, float py) {
        float best = 1e9f;
        for (size_t i = 0; i < points.size(); ++i) {
            const auto& a = points[i];
            const auto& b = i + 1 < points.size() ? points[i + 1] : points[i];
            const float dx = b[0] - a[0], dy = b[1] - a[1];
            const float len2 = dx * dx + dy * dy;
            const float t = len2 > 0 ? std::clamp(((px - a[0]) * dx + (py - a[1]) * dy) / len2, 0.0f, 1.0f) : 0.0f;
            const float ex = a[0] + t * dx - px, ey = a[1] + t * dy - py;
            best = std::min(best, std::sqrt(ex * ex + ey * ey));
        }
        return best;
    };
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (const auto& p : points) {
        for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
    }
    const float reach = radius + kPaintFade;
    const int mx0 = std::max(0, static_cast<int>(std::floor((lo[0] - reach) * 4))), mx1 = std::min(g.mask_width - 1, static_cast<int>(std::ceil((hi[0] + reach) * 4)));
    const int my0 = std::max(0, static_cast<int>(std::floor((lo[1] - reach) * 4))), my1 = std::min(g.mask_height - 1, static_cast<int>(std::ceil((hi[1] + reach) * 4)));
    size_t changed = 0;
    for (int my = my0; my <= my1; ++my) {
        for (int mx = mx0; mx <= mx1; ++mx) {
            const float d = distance(static_cast<float>(mx) / 4, static_cast<float>(my) / 4);
            if (d >= reach) continue;
            const float a = d <= radius ? 1.0f : 1.0f - (d - radius) / kPaintFade;
            const size_t at = static_cast<size_t>(my) * static_cast<size_t>(g.mask_width) + static_cast<size_t>(mx);
            bool any = false;
            for (size_t i = 0; i < g.masks.size(); ++i) {
                uint8_t& v = g.masks[i][at];
                const uint8_t was = v;
                if (i == mine) v = std::max(v, static_cast<uint8_t>(std::lround(a * 255)));
                else v = static_cast<uint8_t>(std::lround(static_cast<float>(v) * (1.0f - a)));
                any = any || v != was;
            }
            changed += any ? 1 : 0;
        }
    }
    return changed;
}

size_t remove_platform(LotArchitecture& arch, int x0, int y0, int x1, int y1, std::string* why)
{
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    const int ground = std::max(0, -arch.base_floor);
    // What stands on it stays up: walls on the platform's level keep it.
    std::set<std::pair<int, int>> built;
    const WallGraph& g = arch.wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> at;
    for (const auto& p : g.positions) at[p.id] = &p;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (wall_line_level(arch, i) != ground + 1) continue;
        for (int32_t id : {g.lines[i].from, g.lines[i].to}) {
            auto p = at.find(id);
            if (p == at.end()) continue;
            const int cx = static_cast<int>(std::lround(p->second->x)), cy = static_cast<int>(std::lround(p->second->y));
            for (int dx = -1; dx <= 0; ++dx) {
                for (int dy = -1; dy <= 0; ++dy) built.insert({cx + dx, cy + dy});
            }
        }
    }
    std::vector<std::pair<int, int>> gone;
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (!platform_tile(arch, x, y)) continue;
            if (built.contains({x, y})) {
                if (why) *why = "walls stand on it";
                continue;
            }
            gone.push_back({x, y});
        }
    }
    if (gone.empty()) return 0;
    std::set<std::pair<int, int>> going(gone.begin(), gone.end());
    auto stays = [&](int x, int y) { return !going.contains({x, y}) && platform_tile(arch, x, y); };
    // Each tile's skirt type, from the lines round it, for the edges a
    // neighbour left standing now needs.
    auto type_round = [&](int x, int y) {
        for (const TileEdge& edge : tile_edges(x, y)) {
            const int line = platform_line(arch, ground, edge.a, edge.b);
            if (line >= 0) return wall_line_type(arch, static_cast<size_t>(line));
        }
        return static_cast<int32_t>(WallLayer::Foundation);
    };
    struct Need {
        GridPoint a, b;
        int32_t type;
        std::string covering;
    };
    std::vector<Need> needs;
    std::vector<std::pair<GridPoint, GridPoint>> drops;
    for (const auto& [x, y] : gone) {
        for (const TileEdge& edge : tile_edges(x, y)) {
            if (stays(edge.nx, edge.ny)) {
                const int32_t type = type_round(edge.nx, edge.ny);
                needs.push_back({edge.a, edge.b, type, type == WallLayer::Foundation ? std::string(kFoundation.wall) : std::string(kDeck.wall)});
            } else {
                drops.push_back({edge.a, edge.b});
            }
        }
    }
    for (const auto& [a, b] : drops) {
        const int line = platform_line(arch, ground, a, b);
        if (line >= 0) remove_line(arch, line);
    }
    for (const Need& n : needs) add_skirt(arch, ground, n.a, n.b, n.type, n.covering);
    // Corners no platform holds up any more go back down.
    Array3D& e = arch.elevation;
    for (const auto& [x, y] : gone) {
        for (int cx = x; cx <= x + 1; ++cx) {
            for (int cy = y; cy <= y + 1; ++cy) {
                if (stays(cx - 1, cy - 1) || stays(cx, cy - 1) || stays(cx - 1, cy) || stays(cx, cy)) continue;
                lift_corner(e, ground, cx, cy, e.f32(ground, cx, cy), false);
            }
        }
    }
    for (const auto& [x, y] : gone) paint_floor(arch, ground + 1, x, y, x, y, "");
    arch.walls_error.clear();
    return gone.size();
}

bool add_roof(LotArchitecture& arch, int level, GridPoint a, GridPoint b, int32_t type, uint32_t pattern, float angle)
{
    if (a.x == b.x || a.y == b.y || !on_lot(arch, level, a) || !on_lot(arch, level, b)) return false;
    const int roof_level = level + 1;
    while (roof_level >= arch.elevation.depth) {
        if (add_level(arch) < 0) return false;
    }
    RoofEntry e;
    for (const RoofEntry& r : arch.roofs) e.id = std::max(e.id, r.id + 1);
    if (!arch.roofs.empty()) pattern = arch.roofs.back().pattern;
    e.x_from = static_cast<float>(std::min(a.x, b.x)), e.y_from = static_cast<float>(std::min(a.y, b.y));
    e.x_to = static_cast<float>(std::max(a.x, b.x)), e.y_to = static_cast<float>(std::max(a.y, b.y));
    e.level_from = e.level_to = roof_level + arch.base_floor;
    e.type = type;
    e.pattern = pattern;
    e.angle = angle;
    arch.roofs.push_back(e);
    // Gables over the walls round it, on the roof's level: they rise to the
    // roof (and stay flat where it slopes down to them).
    const GridPoint c[4] = {{static_cast<int>(e.x_from), static_cast<int>(e.y_from)}, {static_cast<int>(e.x_to), static_cast<int>(e.y_from)},
        {static_cast<int>(e.x_to), static_cast<int>(e.y_to)}, {static_cast<int>(e.x_from), static_cast<int>(e.y_to)}};
    for (int side = 0; side < 4; ++side) {
        for (const auto& [p, q] : run_segments(c[side], c[(side + 1) % 4])) {
            const int below = find_wall(arch, level, p, q);
            if (below < 0 || wall_line_type(arch, static_cast<size_t>(below)) != WallLayer::Normal) continue;
            if (find_wall(arch, roof_level, p, q) >= 0) continue;
            // Covered as the wall below is, outside and in.
            const std::string left = wall_side_value(arch, static_cast<size_t>(below), 0);
            const std::string right = wall_side_value(arch, static_cast<size_t>(below), 1);
            const int pa = corner_position(arch, roof_level, p);
            const int pb = corner_position(arch, roof_level, q);
            WallGraph::Line line;
            line.layer = next_layer_id(arch);
            line.from = arch.wall_graph.positions[static_cast<size_t>(pa)].id;
            line.to = arch.wall_graph.positions[static_cast<size_t>(pb)].id;
            // The same way round as the wall below, so its sides match.
            const auto& under = arch.wall_graph.lines[static_cast<size_t>(below)];
            const WallGraph::Position* from = nullptr;
            for (const auto& pos : arch.wall_graph.positions) {
                if (pos.id == under.from) from = &pos;
            }
            if (from && (std::lround(from->x) != p.x || std::lround(from->y) != p.y)) std::swap(line.from, line.to);
            arch.wall_graph.lines.push_back(line);
            WallLayer::Entry w;
            w.id = line.layer;
            w.type = WallLayer::Roof;
            w.pattern1 = intern(arch.wall_map, left.empty() ? kDefaultWallPattern : left);
            w.pattern2 = intern(arch.wall_map, right.empty() ? kDefaultWallPattern : right);
            arch.wall_layer.walls[w.id] = w;
        }
    }
    arch.walls_error.clear();
    return true;
}

size_t remove_roofs(LotArchitecture& arch, int level, GridPoint a, GridPoint b, LineMap* map)
{
    const int32_t absolute = level + 1 + arch.base_floor;
    const float x0 = static_cast<float>(std::min(a.x, b.x)), x1 = static_cast<float>(std::max(a.x, b.x));
    const float y0 = static_cast<float>(std::min(a.y, b.y)), y1 = static_cast<float>(std::max(a.y, b.y));
    std::vector<RoofEntry> gone;
    std::erase_if(arch.roofs, [&](const RoofEntry& r) {
        const bool hit = r.level_from == absolute && r.x_from <= x1 && x0 <= r.x_to && r.y_from <= y1 && y0 <= r.y_to;
        if (hit) gone.push_back(r);
        return hit;
    });
    if (gone.empty()) return 0;
    // Their gables: roof-level gable walls round each one.
    WallGraph& g = arch.wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> positions;
    for (const auto& p : g.positions) positions[p.id] = &p;
    std::vector<bool> drop(g.lines.size(), false);
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (wall_line_type(arch, i) != WallLayer::Roof || wall_line_level(arch, i) != level + 1) continue;
        auto pa = positions.find(g.lines[i].from), pb = positions.find(g.lines[i].to);
        if (pa == positions.end() || pb == positions.end()) continue;
        const float mx = (pa->second->x + pb->second->x) / 2, my = (pa->second->y + pb->second->y) / 2;
        for (const RoofEntry& r : gone) {
            const bool on_x = (std::abs(mx - r.x_from) < 0.01f || std::abs(mx - r.x_to) < 0.01f) && my >= r.y_from && my <= r.y_to;
            const bool on_y = (std::abs(my - r.y_from) < 0.01f || std::abs(my - r.y_to) < 0.01f) && mx >= r.x_from && mx <= r.x_to;
            if (on_x || on_y) drop[i] = true;
        }
    }
    // Under a roof that stays, its gables stay too.
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (!drop[i]) continue;
        auto pa = positions.find(g.lines[i].from), pb = positions.find(g.lines[i].to);
        const float mx = (pa->second->x + pb->second->x) / 2, my = (pa->second->y + pb->second->y) / 2;
        for (const RoofEntry& r : arch.roofs) {
            if (r.level_from == absolute && mx >= r.x_from - 0.01f && mx <= r.x_to + 0.01f && my >= r.y_from - 0.01f && my <= r.y_to + 0.01f) drop[i] = false;
        }
    }
    if (map) map->assign(g.lines.size(), -1);
    std::vector<WallGraph::Line> lines;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (drop[i]) {
            arch.wall_layer.walls.erase(g.lines[i].layer);
            continue;
        }
        if (map) (*map)[i] = static_cast<int>(lines.size());
        lines.push_back(g.lines[i]);
    }
    g.lines = std::move(lines);
    std::unordered_map<int32_t, int> used;
    for (const auto& l : g.lines) {
        ++used[l.from];
        ++used[l.to];
    }
    std::erase_if(g.positions, [&](const WallGraph::Position& p) { return !used.contains(p.id); });
    return gone.size();
}

size_t set_roof_pattern(LotArchitecture& arch, uint32_t pattern)
{
    size_t changed = 0;
    for (RoofEntry& r : arch.roofs) {
        if (r.pattern == pattern) continue;
        r.pattern = pattern;
        ++changed;
    }
    return changed;
}

std::vector<GridPoint> sculptable_corners(const LotArchitecture& arch, GridPoint a, GridPoint b)
{
    std::vector<GridPoint> out;
    const Array3D& e = arch.elevation;
    const int ground = std::max(0, -arch.base_floor);
    if (ground >= e.depth) return out;
    const int tiles_w = e.width - 1, tiles_h = e.height - 1;
    // Corners walls and fences stand on.
    std::set<std::pair<int, int>> held;
    std::unordered_map<int32_t, const WallGraph::Position*> positions;
    for (const auto& p : arch.wall_graph.positions) positions[p.id] = &p;
    for (size_t l = 0; l < arch.wall_graph.lines.size(); ++l) {
        if (wall_line_level(arch, l) != ground) continue;
        const auto& line = arch.wall_graph.lines[l];
        for (int32_t id : {line.from, line.to}) {
            auto p = positions.find(id);
            if (p != positions.end()) held.insert({static_cast<int>(std::lround(p->second->x)), static_cast<int>(std::lround(p->second->y))});
        }
    }
    const BuildableTiles tiles = buildable_tiles(arch, ground);
    const int x0 = std::max(1, std::min(a.x, b.x)), x1 = std::min(tiles_w - 1, std::max(a.x, b.x));
    const int y0 = std::max(1, std::min(a.y, b.y)), y1 = std::min(tiles_h - 1, std::max(a.y, b.y));
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (held.contains({x, y})) continue;
            bool ok = !platform_tile(arch, x - 1, y - 1) && !platform_tile(arch, x, y - 1) && !platform_tile(arch, x - 1, y) && !platform_tile(arch, x, y);
            ok = ok && !pool_tile(arch, x - 1, y - 1) && !pool_tile(arch, x, y - 1) && !pool_tile(arch, x - 1, y) && !pool_tile(arch, x, y);
            for (int tx = x - 1; tx <= x && ok; ++tx) {
                for (int ty = y - 1; ty <= y && ok; ++ty) {
                    if (!tiles.tile(tx, ty) || !floor_at(arch, ground, tx, ty).empty()) ok = false;
                }
            }
            if (ok) out.push_back({x, y});
        }
    }
    return out;
}

size_t raise_ground(LotArchitecture& arch, const std::vector<GridPoint>& corners, float delta)
{
    const int ground = std::max(0, -arch.base_floor);
    size_t moved = 0;
    for (const GridPoint& p : corners) {
        if (p.x < 0 || p.y < 0 || p.x >= arch.elevation.width || p.y >= arch.elevation.height) continue;
        moved += flatten(arch, ground, {p}, arch.elevation.f32(ground, p.x, p.y) + delta);
    }
    return moved;
}

size_t smooth_ground(LotArchitecture& arch, const std::vector<GridPoint>& corners)
{
    const int ground = std::max(0, -arch.base_floor);
    const Array3D& e = arch.elevation;
    if (ground >= e.depth) return 0;
    auto at = [&](int x, int y) {
        return e.f32(ground, std::clamp(x, 0, e.width - 1), std::clamp(y, 0, e.height - 1));
    };
    // From the heights before any of them moves.
    std::vector<float> to;
    for (const GridPoint& p : corners) {
        to.push_back((at(p.x, p.y) + at(p.x - 1, p.y) + at(p.x + 1, p.y) + at(p.x, p.y - 1) + at(p.x, p.y + 1)) / 5);
    }
    size_t moved = 0;
    for (size_t i = 0; i < corners.size(); ++i) {
        const GridPoint& p = corners[i];
        if (p.x < 0 || p.y < 0 || p.x >= e.width || p.y >= e.height) continue;
        if (std::abs(to[i] - at(p.x, p.y)) < 0.01f) continue; // smooth already
        moved += flatten(arch, ground, {p}, to[i]);
    }
    return moved;
}

std::vector<float> lot_water(const LotArchitecture& arch, const std::vector<float>& own)
{
    const size_t size = static_cast<size_t>(std::max(0, arch.elevation.width)) * static_cast<size_t>(std::max(0, arch.elevation.height));
    if (arch.water && arch.water->size() == size) return *arch.water;
    if (own.size() == size) return own;
    return std::vector<float>(size, kNoWater);
}

std::vector<GridPoint> pond_corners(const LotArchitecture& arch, GridPoint at, float* level, std::string* why)
{
    const Array3D& e = arch.elevation;
    const int ground = std::max(0, -arch.base_floor);
    const int w = e.width, h = e.height;
    auto fail = [&](const char* reason) {
        if (why) *why = reason;
        return std::vector<GridPoint>{};
    };
    if (ground >= e.depth || at.x < 0 || at.y < 0 || at.x >= w || at.y >= h) return fail("off the lot");
    auto index = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x); };
    // Water may stand where the terrain tools may work; anywhere else it spills.
    std::vector<bool> open(static_cast<size_t>(w) * static_cast<size_t>(h), false);
    for (const GridPoint& c : sculptable_corners(arch, {0, 0}, {w - 1, h - 1})) open[index(c.x, c.y)] = true;
    if (!open[index(at.x, at.y)]) return fail("the ground there is built on");
    auto height = [&](int x, int y) { return e.f32(ground, x, y); };
    // Flood up from `at`, lowest corner first: the first corner reached
    // that can't hold water sets the level.
    using Item = std::pair<float, std::pair<int, int>>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> next;
    std::vector<bool> seen(open.size(), false);
    next.push({height(at.x, at.y), {at.x, at.y}});
    seen[index(at.x, at.y)] = true;
    float top = -1e30f, spill = -1e30f;
    while (!next.empty()) {
        const auto [ht, xy] = next.top();
        next.pop();
        const auto [x, y] = xy;
        if (!open[index(x, y)]) {
            spill = std::max(top, ht);
            break;
        }
        top = std::max(top, ht);
        for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
            const int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= w || ny >= h || seen[index(nx, ny)]) continue;
            seen[index(nx, ny)] = true;
            next.push({height(nx, ny), {nx, ny}});
        }
    }
    // Shallower than this is just wet ground.
    constexpr float kMinDepth = 0.05f;
    if (spill < height(at.x, at.y) + kMinDepth) return fail("the ground there doesn't dip to hold water (lower it first)");
    // The corners under the water, joined to `at`.
    std::vector<GridPoint> out;
    std::vector<bool> in(open.size(), false);
    std::vector<GridPoint> stack{at};
    in[index(at.x, at.y)] = true;
    while (!stack.empty()) {
        const GridPoint c = stack.back();
        stack.pop_back();
        out.push_back(c);
        for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
            const int nx = c.x + dx, ny = c.y + dy;
            if (nx < 0 || ny < 0 || nx >= w || ny >= h || in[index(nx, ny)]) continue;
            if (!open[index(nx, ny)] || height(nx, ny) >= spill) continue;
            in[index(nx, ny)] = true;
            stack.push_back({nx, ny});
        }
    }
    if (level) *level = spill;
    return out;
}

size_t fill_pond(LotArchitecture& arch, const std::vector<float>& own, GridPoint at, std::string* why)
{
    float level = 0;
    const auto corners = pond_corners(arch, at, &level, why);
    if (corners.empty()) return 0;
    const Array3D& e = arch.elevation;
    const int ground = std::max(0, -arch.base_floor);
    std::vector<float> water = lot_water(arch, own);
    auto index = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(e.width) + static_cast<size_t>(x); };
    size_t filled = 0;
    for (const GridPoint& c : corners) {
        float& v = water[index(c.x, c.y)];
        if (v <= e.f32(ground, c.x, c.y)) ++filled;
        v = std::max(v, level);
    }
    // The shore round it at the same level, under the ground there, so the
    // water lies flat out to where it meets the ground.
    for (const GridPoint& c : corners) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                const int x = c.x + dx, y = c.y + dy;
                if (x < 0 || y < 0 || x >= e.width || y >= e.height) continue;
                float& s = water[index(x, y)];
                s = std::max(s, std::min(level, e.f32(ground, x, y)));
            }
        }
    }
    if (filled == 0) {
        if (why) *why = "there's a pond there already";
        return 0;
    }
    arch.water = std::move(water);
    return filled;
}

std::vector<GridPoint> pond_at(const LotArchitecture& arch, const std::vector<float>& own, GridPoint at)
{
    std::vector<GridPoint> out;
    const Array3D& e = arch.elevation;
    const int ground = std::max(0, -arch.base_floor);
    if (ground >= e.depth) return out;
    const std::vector<float> water = lot_water(arch, own);
    auto index = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(e.width) + static_cast<size_t>(x); };
    auto wet = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < e.width && y < e.height && water[index(x, y)] > e.f32(ground, x, y) + 1e-4f;
    };
    // The wet corner at `at`, or else one beside it.
    GridPoint start{-1, -1};
    for (int r = 0; r <= 1 && start.x < 0; ++r) {
        for (int dx = -r; dx <= r && start.x < 0; ++dx) {
            for (int dy = -r; dy <= r && start.x < 0; ++dy) {
                if (wet(at.x + dx, at.y + dy)) start = {at.x + dx, at.y + dy};
            }
        }
    }
    if (start.x < 0) return out;
    std::vector<bool> in(water.size(), false);
    std::vector<GridPoint> stack{start};
    in[index(start.x, start.y)] = true;
    while (!stack.empty()) {
        const GridPoint c = stack.back();
        stack.pop_back();
        out.push_back(c);
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                const int x = c.x + dx, y = c.y + dy;
                if (!wet(x, y) || in[index(x, y)]) continue;
                in[index(x, y)] = true;
                stack.push_back({x, y});
            }
        }
    }
    return out;
}

size_t drain_pond(LotArchitecture& arch, const std::vector<float>& own, GridPoint at)
{
    const auto corners = pond_at(arch, own, at);
    if (corners.empty()) return 0;
    const Array3D& e = arch.elevation;
    std::vector<float> water = lot_water(arch, own);
    auto index = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(e.width) + static_cast<size_t>(x); };
    for (const GridPoint& c : corners) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                const int x = c.x + dx, y = c.y + dy;
                if (x >= 0 && y >= 0 && x < e.width && y < e.height) water[index(x, y)] = kNoWater;
            }
        }
    }
    arch.water = std::move(water);
    return corners.size();
}

uint16_t intern(StringMap& map, std::string_view value)
{
    uint16_t next = 0;
    for (const auto& e : map.entries) {
        if (e.value == value) return e.id;
        next = std::max<uint16_t>(next, static_cast<uint16_t>(e.id + 1));
    }
    if (next == 0) next = 1; // 0 means "none" in the floor grid
    map.entries.push_back({next, std::string(value)});
    return next;
}

void set_u16(Array3D& grid, int level, int x, int y, int component, uint16_t value)
{
    if (level < 0 || x < 0 || y < 0 || level >= grid.depth || x >= grid.width || y >= grid.height) return;
    const size_t offset = ((static_cast<size_t>(level) * static_cast<size_t>(grid.width) + static_cast<size_t>(x)) * static_cast<size_t>(grid.height) +
                              static_cast<size_t>(y)) * grid.element_size + static_cast<size_t>(component) * 2;
    if (offset + 2 > grid.data.size()) return;
    grid.data[offset] = static_cast<uint8_t>(value & 0xFF);
    grid.data[offset + 1] = static_cast<uint8_t>(value >> 8);
}

size_t paint_floor(LotArchitecture& arch, int level, int x0, int y0, int x1, int y1, std::string_view value)
{
    Array3D& pat = arch.floor_patterns;
    if (level < 0 || level >= pat.depth) return 0;
    const uint16_t id = value.empty() ? 0 : intern(arch.floor_map, value);
    size_t changed = 0;
    // Floor can always come up; new floor upstairs needs holding up.
    const BuildableTiles buildable = buildable_tiles(arch, value.empty() ? -1 : level);
    for (int x = std::max(0, std::min(x0, x1)); x <= std::min(pat.width - 1, std::max(x0, x1)); ++x) {
        for (int y = std::max(0, std::min(y0, y1)); y <= std::min(pat.height - 1, std::max(y0, y1)); ++y) {
            if (!buildable.tile(x, y)) continue;
            bool any = false;
            for (int k = 0; k < 4; ++k) {
                if (pat.u16(level, x, y, k) == id) continue;
                set_u16(pat, level, x, y, k, id);
                any = true;
            }
            changed += any ? 1 : 0;
        }
    }
    return changed;
}

size_t paint_floor_room(LotArchitecture& arch, int level, float x, float y, std::string_view value)
{
    Array3D& pat = arch.floor_patterns;
    if (level < 0 || level >= pat.depth) return 0;
    const TriangleGrid grid = compute_rooms(arch, level);
    int tx = 0, ty = 0, t = 0;
    if (!triangle_at(grid.width, grid.height, x, y, tx, ty, t)) return 0;
    const int room = grid.component[grid.index(tx, ty, t)];
    if (room == 0) return paint_floor(arch, level, tx, ty, tx, ty, value);
    const uint16_t id = value.empty() ? 0 : intern(arch.floor_map, value);
    size_t changed = 0;
    const BuildableTiles buildable = buildable_tiles(arch, value.empty() ? -1 : level);
    for (int gx = 0; gx < grid.width; ++gx) {
        for (int gy = 0; gy < grid.height; ++gy) {
            if (!buildable.tile(gx, gy)) continue;
            bool any = false;
            for (int k = 0; k < 4; ++k) {
                if (grid.component[grid.index(gx, gy, k)] != room) continue;
                // The floor grid's triangles go -x, +y, +x, -y: ours backwards.
                if (pat.u16(level, gx, gy, 3 - k) == id) continue;
                set_u16(pat, level, gx, gy, 3 - k, id);
                any = true;
            }
            changed += any ? 1 : 0;
        }
    }
    return changed;
}

std::string floor_at(const LotArchitecture& arch, int level, int x, int y)
{
    const Array3D& pat = arch.floor_patterns;
    if (level < 0 || x < 0 || y < 0 || level >= pat.depth || x >= pat.width || y >= pat.height) return {};
    for (int k = 0; k < 4; ++k) {
        const uint16_t id = pat.u16(level, x, y, k);
        if (id == 0) continue;
        if (const std::string* v = arch.floor_map.find(id)) return *v;
    }
    return {};
}

bool paint_wall_side(LotArchitecture& arch, size_t line, int side, std::string_view value)
{
    if (line >= arch.wall_graph.lines.size()) return false;
    auto it = arch.wall_layer.walls.find(arch.wall_graph.lines[line].layer);
    if (it == arch.wall_layer.walls.end() || it->second.type != WallLayer::Normal) return false;
    const uint16_t id = value.empty() ? uint16_t{0xFFFF} : intern(arch.wall_map, value);
    uint16_t& p = side == 0 ? it->second.pattern1 : it->second.pattern2;
    if (p == id) return false;
    p = id;
    return true;
}

size_t paint_wall_room(LotArchitecture& arch, size_t line_index, int side, std::string_view value)
{
    const WallGraph& g = arch.wall_graph;
    if (line_index >= g.lines.size()) return 0;
    float lx, ly, rx, ry;
    int level = 0;
    if (!side_points(arch, g.lines[line_index], lx, ly, rx, ry, level)) return 0;
    const TriangleGrid grid = compute_rooms(arch, level);
    const int room = side == 0 ? room_in(grid, lx, ly) : room_in(grid, rx, ry);
    // Outdoors: the walls joined to this one (one building's outside).
    std::vector<bool> joined(g.lines.size(), room != 0);
    if (room == 0) {
        std::unordered_map<int32_t, std::vector<size_t>> at;
        for (size_t i = 0; i < g.lines.size(); ++i) {
            at[g.lines[i].from].push_back(i);
            at[g.lines[i].to].push_back(i);
        }
        std::vector<size_t> stack{line_index};
        joined[line_index] = true;
        while (!stack.empty()) {
            const size_t i = stack.back();
            stack.pop_back();
            for (int32_t p : {g.lines[i].from, g.lines[i].to}) {
                for (size_t j : at[p]) {
                    if (joined[j] || line_type(arch, g.lines[j]) != WallLayer::Normal) continue;
                    joined[j] = true;
                    stack.push_back(j);
                }
            }
        }
    }
    size_t changed = 0;
    for (size_t i = 0; i < g.lines.size(); ++i) {
        if (!joined[i] || line_type(arch, g.lines[i]) != WallLayer::Normal) continue;
        int l = 0;
        if (!side_points(arch, g.lines[i], lx, ly, rx, ry, l) || l != level) continue;
        for (int s = 0; s < 2; ++s) {
            const int r = s == 0 ? room_in(grid, lx, ly) : room_in(grid, rx, ry);
            if (r == room && paint_wall_side(arch, i, s, value)) ++changed;
        }
    }
    return changed;
}

std::string wall_side_value(const LotArchitecture& arch, size_t line, int side)
{
    if (line >= arch.wall_graph.lines.size()) return {};
    auto it = arch.wall_layer.walls.find(arch.wall_graph.lines[line].layer);
    if (it == arch.wall_layer.walls.end()) return {};
    const uint16_t id = side == 0 ? it->second.pattern1 : it->second.pattern2;
    const std::string* v = id == 0xFFFF ? nullptr : arch.wall_map.find(id);
    return v ? *v : std::string{};
}

int wall_side_facing(const LotArchitecture& arch, size_t line, float x, float y)
{
    if (line >= arch.wall_graph.lines.size()) return 0;
    const auto* a = position_by_id(arch.wall_graph, arch.wall_graph.lines[line].from);
    const auto* b = position_by_id(arch.wall_graph, arch.wall_graph.lines[line].to);
    if (!a || !b) return 0;
    const float dx = b->x - a->x, dy = b->y - a->y;
    // Left is (dy, -dx).
    const float along_left = (x - a->x) * dy - (y - a->y) * dx;
    return along_left >= 0 ? 0 : 1;
}

} // namespace genie::lot_edit

namespace genie {

void ArchitectureHistory::push(const LotArchitecture& before, int64_t funds)
{
    m_undo.push_back({before, funds});
    if (m_undo.size() > m_limit) m_undo.erase(m_undo.begin());
    m_redo.clear();
}

bool ArchitectureHistory::undo(LotArchitecture& current, int64_t* funds)
{
    if (m_undo.empty()) return false;
    m_redo.push_back({std::move(current), funds ? *funds : 0});
    current = std::move(m_undo.back().arch);
    if (funds) *funds = m_undo.back().funds;
    m_undo.pop_back();
    return true;
}

bool ArchitectureHistory::redo(LotArchitecture& current, int64_t* funds)
{
    if (m_redo.empty()) return false;
    m_undo.push_back({std::move(current), funds ? *funds : 0});
    current = std::move(m_redo.back().arch);
    if (funds) *funds = m_redo.back().funds;
    m_redo.pop_back();
    return true;
}

void ArchitectureHistory::clear()
{
    m_undo.clear();
    m_redo.clear();
}

} // namespace genie

namespace genie::lot_edit {

int add_level(LotArchitecture& arch)
{
    Array3D& elev = arch.elevation;
    Array3D& pat = arch.floor_patterns;
    if (elev.depth <= 0 || elev.width <= 0 || elev.height <= 0 || elev.element_size != 4) return -1;
    // The new floor stands a wall's height over the one below, corner by corner.
    const size_t layer = static_cast<size_t>(elev.width) * static_cast<size_t>(elev.height) * elev.element_size;
    if (elev.data.size() < layer * static_cast<size_t>(elev.depth)) return -1;
    std::vector<uint8_t> top(elev.data.end() - static_cast<std::ptrdiff_t>(layer), elev.data.end());
    for (size_t i = 0; i + 4 <= top.size(); i += 4) {
        float h = 0;
        std::memcpy(&h, &top[i], 4);
        h += kWallHeight;
        std::memcpy(&top[i], &h, 4);
    }
    elev.data.insert(elev.data.end(), top.begin(), top.end());
    ++elev.depth;
    // No floor on it yet.
    if (pat.depth > 0 && pat.width > 0 && pat.height > 0) {
        const size_t floor_layer = static_cast<size_t>(pat.width) * static_cast<size_t>(pat.height) * pat.element_size;
        while (pat.depth < elev.depth) {
            pat.data.resize(pat.data.size() + floor_layer, 0);
            ++pat.depth;
        }
    }
    arch.wall_graph.floors = std::max(arch.wall_graph.floors, elev.depth);
    return elev.depth - 1;
}

} // namespace genie::lot_edit
