// What the ambience hears around the camera: NeighborhoodView's side of the
// game's ambience (see app/ambience.h). The game looks at the "partitions"
// of the scene within a radius of the listener (64-unit cells in the
// neighborhood, tiles on a lot): whether they hold trees, water, open
// ground, or are indoors. This keeps the same facts from the terrain, the
// decorations and the open lot's rooms and water.

#include "app/neighborhood_view.h"

#include <algorithm>
#include <cmath>

namespace genie {
namespace {

constexpr float kHoodCell = 64.0f; // the game's NHPartitionSize
gfx::Vec3 mirror(const gfx::Vec3& v) { return {v.x, v.y, -v.z}; }

// The game's ambience radius by zoom (its NH/Lot AmbienceZoomRadiusCurve).
float lerp(float a, float b, float t) { return a + (b - a) * t; }

} // namespace

void NeighborhoodView::index_hood_ambience(const NeighborhoodTerrain& terrain)
{
    HoodAmbience& a = m_hood_ambience;
    a.grid_w = terrain.grid_w;
    a.grid_h = terrain.grid_h;
    a.water.assign(terrain.heights.size(), 0);
    for (size_t i = 0; i < terrain.heights.size(); ++i) a.water[i] = terrain.heights[i] < terrain.sea_level ? 1 : 0;
    const float size_x = static_cast<float>(std::max(0, terrain.grid_w - 1)) * NeighborhoodTerrain::kGridSize;
    const float size_z = static_cast<float>(std::max(0, terrain.grid_h - 1)) * NeighborhoodTerrain::kGridSize;
    a.cells_w = static_cast<int>(std::ceil(size_x / kHoodCell)) + 1;
    a.cells_h = static_cast<int>(std::ceil(size_z / kHoodCell)) + 1;
    a.flora.assign(static_cast<size_t>(a.cells_w) * static_cast<size_t>(a.cells_h), 0);
}

void NeighborhoodView::index_hood_flora(const std::vector<ObjectDecoration>& flora)
{
    HoodAmbience& a = m_hood_ambience;
    if (a.flora.empty()) return;
    // Decorations are in the game's world space (x, y across the ground),
    // which is the terrain's x and z.
    for (const ObjectDecoration& o : flora) {
        const int cx = static_cast<int>(o.position.x / kHoodCell), cz = static_cast<int>(o.position.y / kHoodCell);
        if (cx < 0 || cz < 0 || cx >= a.cells_w || cz >= a.cells_h) continue;
        auto& n = a.flora[static_cast<size_t>(cz) * static_cast<size_t>(a.cells_w) + static_cast<size_t>(cx)];
        if (n < 0xFFFF) ++n;
    }
}

void NeighborhoodView::index_lot_ambience(int32_t lot, const LotArchitecture& arch, const std::vector<float>& water_vertices)
{
    LotAmbience& a = m_lot_ambience;
    a.lot = lot;
    const int ground = std::max(0, -arch.base_floor);
    std::vector<int> rooms = lot_edit::tile_rooms(arch, ground, a.width, a.height);
    a.outdoor.assign(rooms.size(), 1);
    for (size_t i = 0; i < rooms.size(); ++i) a.outdoor[i] = rooms[i] == 0 ? 1 : 0;
    a.water.assign(rooms.size(), 0);
    // Water triangles (ponds and pools), in lot space: position(3) normal(3).
    for (size_t i = 0; i + 2 < water_vertices.size(); i += 6) {
        const int x = static_cast<int>(std::floor(water_vertices[i])), y = static_cast<int>(std::floor(water_vertices[i + 1]));
        for (int dx = -1; dx <= 0; ++dx) {
            for (int dy = -1; dy <= 0; ++dy) {
                const int tx = x + dx, ty = y + dy;
                if (tx < 0 || ty < 0 || tx >= a.width || ty >= a.height) continue;
                a.water[static_cast<size_t>(tx) * static_cast<size_t>(a.height) + static_cast<size_t>(ty)] = 1;
            }
        }
    }
}

AmbienceScene NeighborhoodView::ambience_scene() const
{
    AmbienceScene s;
    const gfx::OrbitCamera& cam = m_camera;
    const CameraRig::Limits& lim = m_rig.limits();
    // Zoom: 1 all the way in, 0 all the way out (the distance on a log scale).
    if (lim.max_distance > lim.min_distance && lim.min_distance > 0) {
        const float t = std::log(std::max(cam.distance, lim.min_distance) / lim.min_distance) /
            std::log(lim.max_distance / lim.min_distance);
        s.zoom = std::clamp(1.0f - t, 0.0f, 1.0f);
    }
    // Pan: which side of the screen a point (in the camera's space) is on.
    const gfx::Vec3 right{std::cos(cam.yaw), 0, -std::sin(cam.yaw)};
    auto side = [&](float sum_x, float sum_z, float count) {
        if (count <= 0) return 0.0f;
        const gfx::Vec3 d{sum_x / count - cam.target.x, 0, sum_z / count - cam.target.z};
        const float len = std::sqrt(d.x * d.x + d.z * d.z);
        return len > 1e-3f ? std::clamp(dot(d, right) / len, -1.0f, 1.0f) * std::min(1.0f, len / 4.0f) : 0.0f;
    };
    const gfx::Vec3 target = mirror(cam.target); // in the scene (terrain) space

    if (m_selected < 0) {
        s.where = AmbienceScene::Where::Neighborhood;
        const HoodAmbience& a = m_hood_ambience;
        const float radius = lerp(160.0f, 150.0f, s.zoom);
        // Water: terrain below the sea (and the sea past the terrain's edge).
        const float g = NeighborhoodTerrain::kGridSize;
        const int r = static_cast<int>(radius / g);
        const int cx = static_cast<int>(std::lround(target.x / g)), cz = static_cast<int>(std::lround(target.z / g));
        int samples = 0, wet = 0;
        float wx = 0, wz = 0;
        for (int z = cz - r; z <= cz + r; z += 2) {
            for (int x = cx - r; x <= cx + r; x += 2) {
                if ((x - cx) * (x - cx) + (z - cz) * (z - cz) > r * r) continue;
                ++samples;
                const bool off = x < 0 || z < 0 || x >= a.grid_w || z >= a.grid_h;
                if (off || a.water.empty() || a.water[static_cast<size_t>(z) * static_cast<size_t>(a.grid_w) + static_cast<size_t>(x)]) {
                    ++wet;
                    wx += x * g;
                    wz += -z * g; // into the camera's space
                }
            }
        }
        s.water = samples > 0 && wet * 25 >= samples; // a few percent of the circle
        s.water_pan = side(wx, wz, static_cast<float>(wet));
        // Trees, and open ground (cells with none).
        const int cr = static_cast<int>(std::ceil(radius / kHoodCell));
        const int ccx = static_cast<int>(target.x / kHoodCell), ccz = static_cast<int>(target.z / kHoodCell);
        int cells = 0, wooded = 0;
        float fx = 0, fz = 0;
        for (int z = ccz - cr; z <= ccz + cr; ++z) {
            for (int x = ccx - cr; x <= ccx + cr; ++x) {
                if (x < 0 || z < 0 || x >= a.cells_w || z >= a.cells_h) continue;
                ++cells;
                const int n = a.flora[static_cast<size_t>(z) * static_cast<size_t>(a.cells_w) + static_cast<size_t>(x)];
                if (n == 0) continue;
                ++wooded;
                fx += (x + 0.5f) * kHoodCell;
                fz += -(z + 0.5f) * kHoodCell;
            }
        }
        s.flora = wooded > 0;
        s.flora_pan = side(fx, fz, static_cast<float>(wooded));
        s.empty = wooded < cells || cells == 0;
        return s;
    }

    s.where = AmbienceScene::Where::Lot;
    s.light_of_day = static_cast<float>(m_clock.minutes() / (24.0 * 60.0));
    const LotAmbience& a = m_lot_ambience;
    const int32_t open_id = m_lots[static_cast<size_t>(m_selected)].id;
    if (a.lot != open_id || a.width <= 0 || a.height <= 0) return s; // not indexed: an outdoor lot
    // The listener in lot space (tiles).
    const gfx::Mat4 inv = m_lot_world.inverse();
    const float* m = inv.m;
    const float lx = m[0] * target.x + m[4] * target.y + m[8] * target.z + m[12];
    const float ly = m[1] * target.x + m[5] * target.y + m[9] * target.z + m[13];
    const float radius = lerp(20.0f, 8.0f, s.zoom);
    const int r = static_cast<int>(std::ceil(radius));
    const int tx = static_cast<int>(std::floor(lx)), ty = static_cast<int>(std::floor(ly));
    int tiles = 0, outdoors = 0, wet = 0;
    float wx = 0, wz = 0;
    for (int x = tx - r; x <= tx + r; ++x) {
        for (int y = ty - r; y <= ty + r; ++y) {
            const float dx = x + 0.5f - lx, dy = y + 0.5f - ly;
            if (dx * dx + dy * dy > radius * radius) continue;
            ++tiles;
            if (x < 0 || y < 0 || x >= a.width || y >= a.height) {
                ++outdoors; // the street and the neighbors' yards
                continue;
            }
            const size_t i = static_cast<size_t>(x) * static_cast<size_t>(a.height) + static_cast<size_t>(y);
            if (a.outdoor[i]) ++outdoors;
            if (a.water[i]) {
                ++wet;
                // Back to the scene, then into the camera's space.
                const float px = x + 0.5f, py = y + 0.5f;
                const float* w = m_lot_world.m;
                wx += w[0] * px + w[4] * py + w[12];
                wz += -(w[2] * px + w[6] * py + w[14]);
            }
        }
    }
    s.outsideness = tiles > 0 ? static_cast<float>(outdoors) / static_cast<float>(tiles) : 1.0f;
    s.inside = outdoors < tiles;
    s.water = wet > 0;
    s.water_pan = side(wx, wz, static_cast<float>(wet));
    return s;
}

} // namespace genie
