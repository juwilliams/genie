#include "content/lot_editing.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numeric>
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
            bool ok = true;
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
