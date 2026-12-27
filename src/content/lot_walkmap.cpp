#include "content/lot_walkmap.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <queue>
#include <string>
#include <unordered_map>

namespace genie {

namespace {

constexpr float kDiagonalCost = 1.41421356f;
constexpr float kLevelRise = 3.0f; // a straight staircase climbs one storey

bool has_floor(const Array3D& pat, int level, int x, int y)
{
    for (int c = 0; c < 4; ++c) {
        if (pat.u16(level, x, y, c) != 0) return true;
    }
    return false;
}

} // namespace

LotWalkMap::LotWalkMap(const LotArchitecture& arch, const std::vector<Footprint>& objects, const std::vector<Passage>& passages,
    const std::vector<StairPiece>& stairs)
{
    const Array3D& pat = arch.floor_patterns;
    m_width = pat.width;
    m_height = pat.height;
    m_levels = pat.depth;
    m_ground = std::clamp(-arch.base_floor, 0, std::max(0, m_levels - 1));
    m_heights = arch.elevation;
    m_walkable.assign(static_cast<size_t>(m_width) * m_height * m_levels, 0);
    m_near.resize(m_walkable.size());

    // Floors: the ground everywhere, with water over pools; upper levels where floored.
    for (int l = 0; l < m_levels; ++l) {
        for (int x = 0; x < m_width; ++x) {
            for (int y = 0; y < m_height; ++y) {
                if (l == m_ground) m_walkable[index(l, x, y)] = l > 0 && has_floor(pat, l - 1, x, y) ? Water : Free;
                else if (l > m_ground) m_walkable[index(l, x, y)] = has_floor(pat, l, x, y) ? Free : Blocked;
            }
        }
    }

    // (A door's frame stands a little into the tile from either side.)
    constexpr float kFrame = 0.12f;
    std::set<std::tuple<int, int, int>> diagonal_doors; // the tiles they stand on
    for (const Passage& d : passages) {
        if (d.x1 == d.x0 && d.y1 == d.y0) diagonal_doors.insert({level_at(d.x0 + 0.5f, d.y0 + 0.5f, d.z), d.x0, d.y0});
    }

    // Walls and fences.
    std::unordered_map<int32_t, const WallGraph::Position*> at;
    for (const auto& p : arch.wall_graph.positions) at[p.id] = &p;
    for (const auto& line : arch.wall_graph.lines) {
        auto a = at.find(line.from), b = at.find(line.to);
        if (a == at.end() || b == at.end()) continue;
        const WallGraph::Position& p = *a->second;
        const WallGraph::Position& q = *b->second;
        const int level = p.level - arch.base_floor;
        if (level < 0 || level >= m_levels) continue;
        const int x0 = static_cast<int>(std::lround(p.x)), y0 = static_cast<int>(std::lround(p.y));
        const int x1 = static_cast<int>(std::lround(q.x)), y1 = static_cast<int>(std::lround(q.y));
        if (x0 == x1) {
            for (int y = std::min(y0, y1); y < std::max(y0, y1); ++y) m_walls.insert({level, 0, x0, y});
        } else if (y0 == y1) {
            for (int x = std::min(x0, x1); x < std::max(x0, x1); ++x) m_walls.insert({level, 1, x, y0});
        } else {
            // A diagonal wall splits the tiles it crosses: nobody stands
            // there, but for the one a door stands on, gone through by its middle.
            const int steps = std::abs(x1 - x0);
            const int sx = x1 > x0 ? 1 : -1, sy = y1 > y0 ? 1 : -1;
            for (int s = 0; s < steps; ++s) {
                const int tx = x0 + s * sx - (sx < 0 ? 1 : 0), ty = y0 + s * sy - (sy < 0 ? 1 : 0);
                const float ax = static_cast<float>(x0 + s * sx), ay = static_cast<float>(y0 + s * sy);
                const float dx = static_cast<float>(sx), dy = static_cast<float>(sy);
                if (diagonal_doors.contains({level, tx, ty})) {
                    add_wall(level, {ax, ay}, {ax + dx * kFrame, ay + dy * kFrame});
                    add_wall(level, {ax + dx * (1 - kFrame), ay + dy * (1 - kFrame)}, {ax + dx, ay + dy});
                    continue;
                }
                if (tx >= 0 && tx < m_width && ty >= 0 && ty < m_height) m_walkable[index(level, tx, ty)] = Blocked;
                add_wall(level, {ax, ay}, {ax + dx, ay + dy});
            }
        }
    }
    for (const Passage& d : passages) {
        const int level = level_at(d.x0 + 0.5f, d.y0 + 0.5f, d.z);
        const auto open = [&](int along, int x, int y) {
            if (!m_walls.erase({level, along, x, y})) return;
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            const float ex = along ? 1.0f : 0.0f, ey = along ? 0.0f : 1.0f;
            add_wall(level, {fx, fy}, {fx + ex * kFrame, fy + ey * kFrame});
            add_wall(level, {fx + ex * (1 - kFrame), fy + ey * (1 - kFrame)}, {fx + ex, fy + ey});
        };
        if (d.y0 == d.y1 && std::abs(d.x1 - d.x0) == 1) open(0, std::max(d.x0, d.x1), d.y0);
        if (d.x0 == d.x1 && std::abs(d.y1 - d.y0) == 1) open(1, d.x0, std::max(d.y0, d.y1));
    }
    for (const auto& [level, along, x, y] : m_walls) {
        const float fx = static_cast<float>(x), fy = static_cast<float>(y);
        add_wall(level, {fx, fy}, {fx + (along ? 1.0f : 0.0f), fy + (along ? 0.0f : 1.0f)});
    }

    // Objects.
    for (const Footprint& f : objects) {
        const int level = level_at(f.transform[12], f.transform[13], f.transform[14]);
        const bool in_water = water(level, static_cast<int>(std::floor(f.transform[12])), static_cast<int>(std::floor(f.transform[13])));
        for (const auto& t : covered_tiles(f)) {
            if (t[0] < 0 || t[0] >= m_width || t[1] < 0 || t[1] >= m_height) continue;
            uint8_t& tile = m_walkable[index(level, t[0], t[1])];
            // (A ladder and a diving board reach out over the water from its edge.)
            if (tile == Water && !in_water) continue;
            tile = f.walked_over && tile != Blocked ? WalkedOver : Blocked;
        }
        if (f.walked_over) continue;
        const float* m = f.transform;
        const auto to_lot = [&](float x, float y) { return Point{m[0] * x + m[4] * y + m[12], m[1] * x + m[5] * y + m[13]}; };
        add_obstacle(level, {{to_lot(f.min[0], f.min[1]), to_lot(f.max[0], f.min[1]), to_lot(f.max[0], f.max[1]), to_lot(f.min[0], f.max[1])}, 4});
    }
    add_flights(stairs);
}

void LotWalkMap::add_obstacle(int level, const Obstacle& o)
{
    if (level < 0 || level >= m_levels) return;
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (int i = 0; i < o.count; ++i) {
        for (int a = 0; a < 2; ++a) {
            lo[a] = std::min(lo[a], o.corners[static_cast<size_t>(i)][static_cast<size_t>(a)] - kBody);
            hi[a] = std::max(hi[a], o.corners[static_cast<size_t>(i)][static_cast<size_t>(a)] + kBody);
        }
    }
    const int x0 = std::max(0, static_cast<int>(std::floor(lo[0]))), x1 = std::min(m_width - 1, static_cast<int>(std::floor(hi[0])));
    const int y0 = std::max(0, static_cast<int>(std::floor(lo[1]))), y1 = std::min(m_height - 1, static_cast<int>(std::floor(hi[1])));
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) m_near[index(level, x, y)].push_back(static_cast<uint32_t>(m_obstacles.size()));
    }
    m_obstacles.push_back(o);
}

float LotWalkMap::distance(const Obstacle& o, Point p)
{
    float nearest = 1e9f;
    int left = 0, right = 0;
    for (int i = 0; i < (o.count == 2 ? 1 : o.count); ++i) {
        const Point a = o.corners[static_cast<size_t>(i)], b = o.corners[static_cast<size_t>((i + 1) % o.count)];
        const float ex = b[0] - a[0], ey = b[1] - a[1], px = p[0] - a[0], py = p[1] - a[1];
        const float length = ex * ex + ey * ey;
        const float t = length > 0 ? std::clamp((px * ex + py * ey) / length, 0.0f, 1.0f) : 0.0f;
        nearest = std::min(nearest, std::hypot(px - ex * t, py - ey * t));
        (ex * py - ey * px >= 0 ? left : right)++;
    }
    return o.count > 2 && (left == 0 || right == 0) ? 0.0f : nearest;
}

float LotWalkMap::clearance(int level, Point p) const
{
    const int x = static_cast<int>(std::floor(p[0])), y = static_cast<int>(std::floor(p[1]));
    float out = kBody;
    if (level < 0 || level >= m_levels || x < 0 || x >= m_width || y < 0 || y >= m_height) return out;
    for (const uint32_t i : m_near[index(level, x, y)]) out = std::min(out, distance(m_obstacles[i], p));
    return out;
}

void LotWalkMap::add_flights(const std::vector<StairPiece>& stairs)
{
    // Pieces in a line, a quarter tile apart and a step apart in height,
    // belong to one flight.
    std::vector<size_t> parent(stairs.size());
    for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
    auto root = [&](size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    for (size_t i = 0; i < stairs.size(); ++i) {
        if (stairs[i].straight) continue;
        for (size_t j = i + 1; j < stairs.size(); ++j) {
            if (stairs[j].straight) continue;
            const float dx = std::abs(stairs[i].x - stairs[j].x), dy = std::abs(stairs[i].y - stairs[j].y);
            const float dz = std::abs(stairs[i].z - stairs[j].z);
            const bool in_line = (dx < 0.1f && dy <= 0.6f) || (dy < 0.1f && dx <= 0.6f);
            if (in_line && dz <= 0.45f) parent[root(i)] = root(j);
        }
    }
    std::unordered_map<size_t, std::pair<size_t, size_t>> ends; // group -> (lowest, highest) piece
    for (size_t i = 0; i < stairs.size(); ++i) {
        if (stairs[i].straight) continue;
        auto [it, added] = ends.try_emplace(root(i), i, i);
        if (stairs[i].z < stairs[it->second.first].z) it->second.first = i;
        if (stairs[i].z > stairs[it->second.second].z) it->second.second = i;
    }
    auto tile = [](float v) { return static_cast<int>(std::floor(v)); };
    auto add = [&](Flight f, const std::vector<std::array<int, 2>>& steps) {
        if (f.high_level <= f.low_level || f.low_x < 0 || f.low_y < 0 || f.low_x >= m_width || f.low_y >= m_height ||
            f.high_x < 0 || f.high_y < 0 || f.high_x >= m_width || f.high_y >= m_height) {
            return;
        }
        // Nobody stands on the steps themselves, on either level.
        for (const auto& t : steps) {
            if (t[0] < 0 || t[1] < 0 || t[0] >= m_width || t[1] >= m_height) continue;
            m_walkable[index(f.low_level, t[0], t[1])] = 0;
            m_walkable[index(f.high_level, t[0], t[1])] = 0;
        }
        const bool dup = std::any_of(m_flights.begin(), m_flights.end(), [&](const Flight& g) {
            return g.low_level == f.low_level && g.low_x == f.low_x && g.low_y == f.low_y && g.high_level == f.high_level &&
                   g.high_x == f.high_x && g.high_y == f.high_y;
        });
        if (!dup) m_flights.push_back(f);
    };

    for (const StairPiece& s : stairs) {
        if (!s.straight) continue;
        const int dx = static_cast<int>(std::lround(-std::sin(s.yaw))), dy = static_cast<int>(std::lround(std::cos(s.yaw)));
        if (std::abs(dx) + std::abs(dy) != 1) continue;
        const int x0 = tile(s.x), y0 = tile(s.y);
        Flight f;
        f.low_x = x0 - dx, f.low_y = y0 - dy;
        f.high_x = x0 + 4 * dx, f.high_y = y0 + 4 * dy;
        f.low_level = level_at(f.low_x + 0.5f, f.low_y + 0.5f, s.z + 0.05f);
        f.high_level = level_at(f.high_x + 0.5f, f.high_y + 0.5f, s.z + kLevelRise);
        const float bx = x0 + 0.5f - dx * 0.5f, by = y0 + 0.5f - dy * 0.5f;
        const float tx = x0 + 0.5f + dx * 3.5f, ty = y0 + 0.5f + dy * 3.5f;
        f.bottom = {bx, by, floor_height(f.low_level, bx, by), f.low_level, false};
        f.top = {tx, ty, floor_height(f.high_level, tx, ty), f.high_level, true};
        std::vector<std::array<int, 2>> steps;
        for (int k = 0; k < 4; ++k) steps.push_back({x0 + k * dx, y0 + k * dy});
        add(f, steps);
    }

    for (const auto& [group, pair] : ends) {
        const StairPiece& low = stairs[pair.first];
        const StairPiece& high = stairs[pair.second];
        if (high.z - low.z < 0.3f) continue;
        // The flight climbs along x or y; its foot is half a tile before the
        // lowest piece, its head half a tile past the highest.
        const bool along_x = std::abs(high.x - low.x) > std::abs(high.y - low.y);
        const float dx = along_x ? (high.x > low.x ? 1.0f : -1.0f) : 0.0f;
        const float dy = along_x ? 0.0f : (high.y > low.y ? 1.0f : -1.0f);
        const float foot[2] = {low.x - dx * 0.5f, low.y - dy * 0.5f};
        const float head[2] = {high.x + dx * 0.5f, high.y + dy * 0.5f};
        Flight f;
        f.low_x = tile(foot[0]), f.low_y = tile(foot[1]);
        f.high_x = tile(head[0]), f.high_y = tile(head[1]);
        f.low_level = level_at(foot[0], foot[1], low.z + 0.05f);
        f.high_level = level_at(head[0], head[1], high.z + 0.3f);
        if (f.high_level <= f.low_level) continue;
        f.bottom = {low.x, low.y, floor_height(f.low_level, low.x, low.y), f.low_level, false};
        const float tx = high.x + dx * 0.25f, ty = high.y + dy * 0.25f;
        f.top = {tx, ty, floor_height(f.high_level, tx, ty), f.high_level, true};
        std::vector<std::array<int, 2>> steps;
        for (size_t i = 0; i < stairs.size(); ++i) {
            if (!stairs[i].straight && root(i) == group) steps.push_back({tile(stairs[i].x + dx * 0.01f), tile(stairs[i].y + dy * 0.01f)});
        }
        add(f, steps);
    }
}

std::vector<std::array<int, 2>> LotWalkMap::covered_tiles(const Footprint& f)
{
    std::vector<std::array<int, 2>> out;
    const float* m = f.transform;
    auto to_lot = [&](float x, float y) { return std::array<float, 2>{m[0] * x + m[4] * y + m[12], m[1] * x + m[5] * y + m[13]}; };
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (float x : {f.min[0], f.max[0]}) {
        for (float y : {f.min[1], f.max[1]}) {
            const auto p = to_lot(x, y);
            for (int a = 0; a < 2; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
    }
    // Tile middles inside the rectangle, tested in the object's own space.
    const float det = m[0] * m[5] - m[4] * m[1];
    for (int x = static_cast<int>(std::floor(lo[0])); x <= static_cast<int>(std::floor(hi[0])); ++x) {
        for (int y = static_cast<int>(std::floor(lo[1])); y <= static_cast<int>(std::floor(hi[1])); ++y) {
            if (std::abs(det) < 1e-6f) break;
            const float px = x + 0.5f - m[12], py = y + 0.5f - m[13];
            const float ox = (m[5] * px - m[4] * py) / det, oy = (-m[1] * px + m[0] * py) / det;
            if (ox >= f.min[0] && ox <= f.max[0] && oy >= f.min[1] && oy <= f.max[1]) out.push_back({x, y});
        }
    }
    const std::array<int, 2> own{static_cast<int>(std::floor(m[12])), static_cast<int>(std::floor(m[13]))};
    if (std::find(out.begin(), out.end(), own) == out.end()) out.push_back(own);
    return out;
}

bool LotWalkMap::walked_over(std::string_view model)
{
    constexpr std::string_view kFlower = "flower";
    return model.size() >= kFlower.size() && std::equal(kFlower.begin(), kFlower.end(), model.begin(), [](char a, char b) {
        return a == static_cast<char>(std::tolower(static_cast<unsigned char>(b)));
    });
}

void LotWalkMap::add_passages(std::vector<Passage>& out, std::string_view model, float x, float y, float z, float yaw)
{
    std::string name(model);
    std::ranges::transform(name, name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const bool diagonal = name.find("diagonal") != std::string::npos;
    const float s = std::sin(yaw), c = std::cos(yaw);
    const auto tile = [](float v) { return static_cast<int>(std::floor(v)); };
    // It joins the tile it stands on to the one across its wall; a two-tile
    // one reaches a tile along its +x. The diagonal ones are turned squarely
    // too, the model itself standing from corner to corner: the second tile
    // is the one along +x and +y.
    for (int k = 0; k <= (name.find("twotile") != std::string::npos ? 1 : 0); ++k) {
        const float hx = x + k * (diagonal ? c - s : c), hy = y + k * (diagonal ? s + c : s);
        if (diagonal) out.push_back({z, tile(hx), tile(hy), tile(hx), tile(hy)});
        else out.push_back({z, tile(hx), tile(hy), tile(hx + s), tile(hy - c)});
    }
}

uint8_t LotWalkMap::kind(int level, int x, int y) const
{
    if (level < 0 || level >= m_levels || x < 0 || x >= m_width || y < 0 || y >= m_height) return Blocked;
    return m_walkable[index(level, x, y)];
}

bool LotWalkMap::walkable(int level, int x, int y) const { return open_to(false, level, x, y); }

bool LotWalkMap::water(int level, int x, int y) const { return kind(level, x, y) == Water; }

int LotWalkMap::water_tiles() const { return static_cast<int>(std::count(m_walkable.begin(), m_walkable.end(), Water)); }

bool LotWalkMap::open_to(bool swimming, int level, int x, int y) const
{
    const uint8_t k = kind(level, x, y);
    return swimming ? k == Water : k == Free || k == WalkedOver;
}

bool LotWalkMap::open_edge(int level, int x, int y, int dx, int dy) const
{
    if (dx == 1) return !m_walls.contains({level, 0, x + 1, y});
    if (dx == -1) return !m_walls.contains({level, 0, x, y});
    if (dy == 1) return !m_walls.contains({level, 1, x, y + 1});
    return !m_walls.contains({level, 1, x, y});
}

bool LotWalkMap::can_step(int level, int x, int y, int dx, int dy) const
{
    const bool swimming = water(level, x, y);
    if (!open_to(swimming, level, x + dx, y + dy)) return false;
    if (dx == 0 || dy == 0) return open_edge(level, x, y, dx, dy);
    // Diagonals: both ways around the corner must be open, so Sims don't
    // cut through the end of a wall or squeeze between two objects.
    return open_to(swimming, level, x + dx, y) && open_to(swimming, level, x, y + dy) && open_edge(level, x, y, dx, 0) &&
           open_edge(level, x + dx, y, 0, dy) && open_edge(level, x, y, 0, dy) && open_edge(level, x, y + dy, dx, 0);
}

int LotWalkMap::level_at(float x, float y, float z) const
{
    int level = m_ground;
    const int cx = std::clamp(static_cast<int>(std::floor(x)), 0, std::max(0, m_heights.width - 1));
    const int cy = std::clamp(static_cast<int>(std::floor(y)), 0, std::max(0, m_heights.height - 1));
    for (int l = m_ground; l < m_heights.depth; ++l) {
        if (m_heights.f32(l, cx, cy) <= z + 0.1f) level = l;
    }
    return level;
}

float LotWalkMap::floor_height(int level, float x, float y) const
{
    if (m_heights.depth == 0) return 0;
    level = std::clamp(level, 0, m_heights.depth - 1);
    const float fx = std::clamp(x, 0.0f, static_cast<float>(m_heights.width - 1));
    const float fy = std::clamp(y, 0.0f, static_cast<float>(m_heights.height - 1));
    const int x0 = std::min(static_cast<int>(fx), m_heights.width - 2), y0 = std::min(static_cast<int>(fy), m_heights.height - 2);
    if (x0 < 0 || y0 < 0) return m_heights.f32(level, 0, 0);
    const float tx = fx - x0, ty = fy - y0;
    const float a = m_heights.f32(level, x0, y0) * (1 - tx) + m_heights.f32(level, x0 + 1, y0) * tx;
    const float b = m_heights.f32(level, x0, y0 + 1) * (1 - tx) + m_heights.f32(level, x0 + 1, y0 + 1) * tx;
    return a * (1 - ty) + b * ty;
}

bool LotWalkMap::clear_line(int level, Point a, Point b) const
{
    // Follows the line tile by tile; every crossing must be a legal step.
    int tx = static_cast<int>(std::floor(a[0])), ty = static_cast<int>(std::floor(a[1]));
    const float length = std::hypot(b[0] - a[0], b[1] - a[1]);
    const int samples = std::max(1, static_cast<int>(std::ceil(length / 0.05f)));
    // With room for the body all the way, but where it starts or ends beside
    // something: from there it must soon be clear of it.
    constexpr float kLeave = 0.5f; // how much farther from it, by the distance walked
    const float room_a = clearance(level, a), room_b = clearance(level, b);
    for (int s = 1; s <= samples; ++s) {
        const float t = static_cast<float>(s) / samples;
        const Point at{a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t};
        const float needed = std::min({kBody, room_a + kLeave * length * t, room_b + kLeave * length * (1 - t)});
        if (clearance(level, at) < needed - 0.01f) return false;
        const int nx = static_cast<int>(std::floor(at[0]));
        const int ny = static_cast<int>(std::floor(at[1]));
        if (nx == tx && ny == ty) continue;
        if (std::abs(nx - tx) > 1 || std::abs(ny - ty) > 1 || !can_step(level, tx, ty, nx - tx, ny - ty)) return false;
        if (m_walkable[index(level, nx, ny)] == WalkedOver) return false; // no short cuts through the flowers
        tx = nx;
        ty = ny;
    }
    return true;
}

std::vector<LotWalkMap::Waypoint> LotWalkMap::find_path(int from_level, Point from, int to_level, Point to) const
{
    if (m_width == 0 || m_height == 0 || from_level < 0 || from_level >= m_levels || to_level < 0 || to_level >= m_levels) return {};
    auto clamp_tile = [&](float v, int size) { return std::clamp(static_cast<int>(std::floor(v)), 0, size - 1); };
    const int sx = clamp_tile(from[0], m_width), sy = clamp_tile(from[1], m_height);
    const int gx = clamp_tile(to[0], m_width), gy = clamp_tile(to[1], m_height);
    const size_t start = index(from_level, sx, sy), goal = index(to_level, gx, gy);

    // Stairs by the tile at either end.
    std::unordered_multimap<size_t, std::pair<size_t, size_t>> links; // node -> (node, flight)
    for (size_t f = 0; f < m_flights.size(); ++f) {
        const Flight& fl = m_flights[f];
        const size_t a = index(fl.low_level, fl.low_x, fl.low_y), b = index(fl.high_level, fl.high_x, fl.high_y);
        links.insert({a, {b, f}});
        links.insert({b, {a, f}});
    }

    const size_t n = m_walkable.size();
    std::vector<float> cost(n, 1e30f);
    std::vector<int64_t> came(n, -1);
    std::vector<int> via(n, -1); // flight taken to get here, -1 for a step
    auto xy = [&](size_t id, int& l, int& x, int& y) {
        y = static_cast<int>(id % m_height);
        x = static_cast<int>((id / m_height) % m_width);
        l = static_cast<int>(id / m_height / m_width);
    };
    auto h = [&](size_t id) {
        int l, x, y;
        xy(id, l, x, y);
        const float dx = static_cast<float>(std::abs(x - gx)), dy = static_cast<float>(std::abs(y - gy));
        return std::max(dx, dy) + (kDiagonalCost - 1) * std::min(dx, dy);
    };
    auto near_goal = [&](size_t id) {
        int l, x, y;
        xy(id, l, x, y);
        return h(id) + (l == to_level ? 0.0f : 0.5f);
    };
    using Entry = std::pair<float, size_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
    cost[start] = 0;
    open.push({h(start), start});
    size_t best = start;
    float best_h = near_goal(start);
    while (!open.empty()) {
        const auto [f, cur] = open.top();
        open.pop();
        if (f > cost[cur] + h(cur) + 1e-4f) continue;
        if (near_goal(cur) < best_h) {
            best_h = near_goal(cur);
            best = cur;
        }
        if (cur == goal) break;
        int l, x, y;
        xy(cur, l, x, y);
        auto relax = [&](size_t next, float step, int flight) {
            const float c = cost[cur] + step;
            if (c < cost[next]) {
                cost[next] = c;
                came[next] = static_cast<int64_t>(cur);
                via[next] = flight;
                open.push({c + h(next), next});
            }
        };
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                if ((dx == 0 && dy == 0) || !can_step(l, x, y, dx, dy)) continue;
                const float cx = x + 0.5f, cy = y + 0.5f, fx = static_cast<float>(dx), fy = static_cast<float>(dy);
                // Between things that reach into the tiles from beside them
                // (a sofa's arm) only if there's no other way that's near.
                constexpr float kSqueeze = 4.0f;
                float room = kBody;
                for (const float t : {0.25f, 0.5f, 0.75f, 1.0f}) room = std::min(room, clearance(l, {cx + fx * t, cy + fy * t}));
                const float tight = (kBody - room) / kBody * kSqueeze;
                constexpr float kFlowers = 3.0f;
                const size_t next = index(l, x + dx, y + dy);
                relax(next, (dx != 0 && dy != 0 ? kDiagonalCost : 1.0f) + tight + (m_walkable[next] == WalkedOver ? kFlowers : 0.0f), -1);
            }
        }
        auto [lo, hi] = links.equal_range(cur);
        for (auto it = lo; it != hi; ++it) {
            int l2, x2, y2;
            xy(it->second.first, l2, x2, y2);
            if (!walkable(l2, x2, y2)) continue;
            relax(it->second.first, static_cast<float>(std::abs(x2 - x) + std::abs(y2 - y)) + 1.0f, static_cast<int>(it->second.second));
        }
    }

    // Back to the start: tile middles, with the stairs' own points where a
    // flight was taken. Fixed points aren't straightened away.
    struct Raw {
        Waypoint w;
        bool fixed = false;
    };
    std::vector<Raw> raw;
    for (int64_t at = static_cast<int64_t>(best); at >= 0 && static_cast<size_t>(at) != start; at = came[static_cast<size_t>(at)]) {
        int l, x, y;
        xy(static_cast<size_t>(at), l, x, y);
        const float cx = x + 0.5f, cy = y + 0.5f;
        if (via[static_cast<size_t>(at)] >= 0) {
            const Flight& fl = m_flights[static_cast<size_t>(via[static_cast<size_t>(at)])];
            const bool up = l == fl.high_level;
            // Reversed below: entering the flight, along it, then off it.
            raw.push_back({{cx, cy, floor_height(l, cx, cy), l, false}, true});
            Waypoint far_end = up ? fl.top : fl.bottom;
            far_end.climb = true;
            raw.push_back({far_end, true});
            Waypoint near_end = up ? fl.bottom : fl.top;
            near_end.climb = false;
            raw.push_back({near_end, true});
        } else {
            raw.push_back({{cx, cy, floor_height(l, cx, cy), l, false}, false});
        }
    }
    std::reverse(raw.begin(), raw.end());
    if (best == goal) {
        if (!raw.empty() && !raw.back().fixed) {
            raw.back().w.x = to[0];
            raw.back().w.y = to[1];
            raw.back().w.z = floor_height(to_level, to[0], to[1]);
        } else if (std::hypot(to[0] - from[0], to[1] - from[1]) > 0.01f) {
            raw.push_back({{to[0], to[1], floor_height(to_level, to[0], to[1]), to_level, false}, false});
        }
    }
    if (raw.empty()) return {};

    // The middle of the tile it starts on, or ends on, where cutting straight
    // from (or to) the exact spot would clip a corner.
    const auto middle = [&](int level, int x, int y) {
        return Raw{{x + 0.5f, y + 0.5f, floor_height(level, x + 0.5f, y + 0.5f), level, false}, false};
    };
    if (raw.size() > 1 && best == goal && !raw.back().fixed && kind(to_level, gx, gy) != Blocked) {
        const Waypoint& before = raw[raw.size() - 2].w;
        if (before.level == to_level && !clear_line(to_level, {before.x, before.y}, to)) raw.insert(raw.end() - 1, middle(to_level, gx, gy));
    }
    if (best != start && raw.front().w.level == from_level && kind(from_level, sx, sy) != Blocked &&
        !clear_line(from_level, from, {raw.front().w.x, raw.front().w.y})) {
        raw.insert(raw.begin(), middle(from_level, sx, sy));
    }

    // Straighten: on one level, skip corners while the straight line stays walkable.
    std::vector<Waypoint> out;
    Waypoint here{from[0], from[1], floor_height(from_level, from[0], from[1]), from_level, false};
    size_t i = 0;
    while (i < raw.size()) {
        size_t far = i;
        if (!raw[i].fixed) {
            for (size_t j = i + 1; j < raw.size() && !raw[j].fixed && raw[j].w.level == here.level; ++j) {
                if (clear_line(here.level, {here.x, here.y}, {raw[j].w.x, raw[j].w.y})) far = j;
            }
        }
        out.push_back(raw[far].w);
        here = raw[far].w;
        i = far + 1;
    }
    return out;
}

} // namespace genie
