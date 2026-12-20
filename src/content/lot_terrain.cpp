#include "content/lot_terrain.h"

#include "content/binary_reader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>
#include <format>

namespace genie {

namespace {

constexpr uint32_t kLocalGroup = 0xFFFFFFFF;

std::optional<std::vector<uint8_t>> read_local(const DbpfPackage& package, uint32_t type, uint32_t instance, std::string& error)
{
    const DbpfEntry* entry = package.find(ResourceKey{type, kLocalGroup, instance, 0});
    if (!entry) {
        error = std::format("lot has no resource {:08X}:{:X}", type, instance);
        return std::nullopt;
    }
    return package.read(*entry, error);
}

// The 64-byte name field every lot resource starts with, then its type id
// and version.
bool read_header(BinaryReader& r, uint32_t type, uint32_t& version, std::string& error)
{
    r.skip(64);
    const uint32_t id = r.u32();
    version = r.u32();
    if (!r.ok() || id != type) {
        error = std::format("resource is not {:08X}", type);
        return false;
    }
    return true;
}

// Tile-corner grid helpers over a 3D array level (x-major).
struct Grid {
    const Array3D& a;
    int level;
    float at(int x, int y) const
    {
        x = std::clamp(x, 0, a.width - 1);
        y = std::clamp(y, 0, a.height - 1);
        return a.f32(level, x, y);
    }
};

void push_vertex(LotSurface& s, float x, float y, float z, const float n[3])
{
    s.vertices.insert(s.vertices.end(), {x, y, z, n[0], n[1], n[2]});
}

// Pattern components: x, y, z, w = triangles on the tile's -x, +y, +x, -y sides.
int filled_mask(const Array3D& pat, int level, int x, int y)
{
    if (level < 0 || level >= pat.depth) return 0;
    return (pat.u16(level, x, y, 3) ? 1 : 0) | (pat.u16(level, x, y, 2) ? 2 : 0) | (pat.u16(level, x, y, 1) ? 4 : 0) |
           (pat.u16(level, x, y, 0) ? 8 : 0);
}

// One tile as four triangles about its middle, skipping those in `skip`.
// Corners 0..3 are (x, y), (x+1, y), (x+1, y+1), (x, y+1).
void add_tile(LotSurface& s, float x, float y, const float h[4], const float n[5][3], int skip)
{
    const uint32_t base = static_cast<uint32_t>(s.vertices.size() / 6);
    const float cx[4] = {x, x + 1, x + 1, x}, cy[4] = {y, y, y + 1, y + 1};
    for (int k = 0; k < 4; ++k) push_vertex(s, cx[k], cy[k], h[k], n[k]);
    push_vertex(s, x + 0.5f, y + 0.5f, (h[0] + h[1] + h[2] + h[3]) / 4, n[4]);
    // Triangles by side: -y (bit 1), +x (2), +y (4), -x (8); counter-clockwise from above.
    const uint32_t tris[4][3] = {{0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}};
    for (int t = 0; t < 4; ++t) {
        if (skip & (1 << t)) continue;
        s.indices.insert(s.indices.end(), {base + tris[t][0], base + tris[t][1], base + tris[t][2]});
    }
}

} // namespace

std::optional<Array2D> Array2D::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    uint32_t version = 0;
    if (!read_header(r, type_ids::Lot2DArray, version, error)) return std::nullopt;
    if (r.var_string() != "c2DArray") {
        error = "not a c2DArray";
        return std::nullopt;
    }
    Array2D a;
    a.width = r.i32();
    a.height = r.i32();
    if (!r.ok() || a.width <= 0 || a.height <= 0 || a.width > 8192 || a.height > 8192) {
        error = "2D array has bad dimensions";
        return std::nullopt;
    }
    const size_t cells = static_cast<size_t>(a.width) * a.height;
    a.element_size = r.remaining() / cells;
    if (a.element_size == 0) {
        error = "2D array is truncated";
        return std::nullopt;
    }
    a.data.assign(data.begin() + static_cast<std::ptrdiff_t>(r.pos()), data.begin() + static_cast<std::ptrdiff_t>(r.pos() + cells * a.element_size));
    return a;
}

std::optional<LotTextures> LotTextures::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    uint32_t version = 0;
    if (!read_header(r, type_ids::LotTextures, version, error)) return std::nullopt;
    LotTextures t;
    t.width = r.i32();
    t.height = r.i32();
    t.base = r.var_string();
    const int32_t count = r.i32();
    if (!r.ok() || count < 0 || count > 64) {
        error = "lot textures are malformed";
        return std::nullopt;
    }
    for (int32_t i = 0; i < count && r.ok(); ++i) t.paints.push_back(r.var_string());
    if (!r.ok()) {
        error = "lot textures are truncated";
        return std::nullopt;
    }
    return t;
}

std::optional<std::vector<LotPool>> LotPool::parse_all(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    uint32_t version = 0;
    if (!read_header(r, type_ids::LotPool, version, error)) return std::nullopt;
    const int32_t count = r.i32();
    if (!r.ok() || count < 0 || count > 1024) {
        error = "pools are malformed";
        return std::nullopt;
    }
    std::vector<LotPool> out;
    for (int32_t i = 0; i < count && r.ok(); ++i) {
        LotPool p;
        p.id = r.i32();
        p.x = r.f32();
        p.y = r.f32();
        p.level = r.i32();
        p.x_size = r.i32();
        p.y_size = r.i32();
        r.i32();
        p.depth = r.f32();
        r.i32();
        out.push_back(p);
    }
    if (!r.ok()) {
        error = "pools are truncated";
        return std::nullopt;
    }
    return out;
}

std::optional<LotGround> LotGround::load(const DbpfPackage& package, std::string& error)
{
    LotGround g;
    auto tex = read_local(package, type_ids::LotTextures, lot_instances::GroundTextures, error);
    auto textures = tex ? LotTextures::parse(*tex, error) : std::nullopt;
    if (!textures) return std::nullopt;
    g.textures = std::move(*textures);
    g.mask_width = g.textures.width * 4 + 1;
    g.mask_height = g.textures.height * 4 + 1;
    const size_t mask_size = static_cast<size_t>(g.mask_width) * g.mask_height;
    for (size_t i = 0; i < g.textures.paints.size(); ++i) {
        std::string e;
        auto d = read_local(package, type_ids::Lot2DArray, lot_instances::FirstPaintMask + static_cast<uint32_t>(i), e);
        auto mask = d ? Array2D::parse(*d, e) : std::nullopt;
        if (mask && mask->element_size == 1 && mask->data.size() == mask_size) {
            g.masks.push_back(std::move(mask->data));
        } else {
            g.masks.emplace_back(mask_size, 0); // unreadable: paint nothing
        }
    }
    std::string e;
    if (auto d = read_local(package, type_ids::Lot2DArray, lot_instances::WaterHeights, e)) {
        if (auto w = Array2D::parse(*d, e); w && w->element_size == 4) g.water = std::move(*w);
    }
    if (auto d = read_local(package, type_ids::LotPool, lot_instances::Pools, e)) {
        if (auto p = LotPool::parse_all(*d, e)) g.pools = std::move(*p);
    }
    return g;
}

LotSurface build_ground(const LotArchitecture& arch)
{
    LotSurface s;
    const Array3D& elev = arch.elevation;
    const Array3D& pat = arch.floor_patterns;
    const int ground = std::clamp(-arch.base_floor, 0, std::max(0, elev.depth - 1));
    if (elev.depth == 0) return s;
    const Grid h{elev, ground};
    auto normal = [&](float x, float y, float* n) {
        const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
        const float dx = (h.at(ix + 1, iy) - h.at(ix - 1, iy)) / 2;
        const float dy = (h.at(ix, iy + 1) - h.at(ix, iy - 1)) / 2;
        const float l = std::sqrt(dx * dx + dy * dy + 1);
        n[0] = -dx / l;
        n[1] = -dy / l;
        n[2] = 1 / l;
    };
    for (int x = 0; x < pat.width; ++x) {
        for (int y = 0; y < pat.height; ++y) {
            // Floors at ground level, and pools dug below it, replace the ground.
            const int covered = filled_mask(pat, ground, x, y) | filled_mask(pat, ground - 1, x, y);
            if (covered == 15) continue;
            const float hts[4] = {h.at(x, y), h.at(x + 1, y), h.at(x + 1, y + 1), h.at(x, y + 1)};
            float n[5][3];
            normal(static_cast<float>(x), static_cast<float>(y), n[0]);
            normal(static_cast<float>(x + 1), static_cast<float>(y), n[1]);
            normal(static_cast<float>(x + 1), static_cast<float>(y + 1), n[2]);
            normal(static_cast<float>(x), static_cast<float>(y + 1), n[3]);
            for (int c = 0; c < 3; ++c) n[4][c] = (n[0][c] + n[1][c] + n[2][c] + n[3][c]) / 4;
            add_tile(s, static_cast<float>(x), static_cast<float>(y), hts, n, covered);
        }
    }
    return s;
}

LotSurface build_water(const LotArchitecture& arch, const LotGround& ground_info)
{
    LotSurface s;
    const Array3D& elev = arch.elevation;
    const Array3D& pat = arch.floor_patterns;
    if (elev.depth == 0) return s;
    const int ground = std::clamp(-arch.base_floor, 0, std::max(0, elev.depth - 1));
    const Grid h{elev, ground};
    const float up[5][3] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};

    // Ponds: the water level above the ground at any corner of a tile.
    // Build mode's water, if it has changed any, else the lot's own.
    const Array2D& w = ground_info.water;
    const bool edited = arch.water && arch.water->size() == static_cast<size_t>(elev.width) * static_cast<size_t>(elev.height);
    if (edited || (w.element_size == 4 && w.width == elev.width && w.height == elev.height)) {
        auto level = [&](int x, int y) {
            if (edited) return (*arch.water)[static_cast<size_t>(y) * static_cast<size_t>(elev.width) + static_cast<size_t>(x)];
            float v;
            std::memcpy(&v, w.data.data() + (static_cast<size_t>(y) * w.width + x) * 4, 4);
            return v;
        };
        for (int x = 0; x < pat.width; ++x) {
            for (int y = 0; y < pat.height; ++y) {
                const float hts[4] = {level(x, y), level(x + 1, y), level(x + 1, y + 1), level(x, y + 1)};
                if (hts[0] <= h.at(x, y) && hts[1] <= h.at(x + 1, y) && hts[2] <= h.at(x + 1, y + 1) && hts[3] <= h.at(x, y + 1)) continue;
                add_tile(s, static_cast<float>(x), static_cast<float>(y), hts, up, 0);
            }
        }
    }

    // Pools: their dug-out tiles, filled to `depth` below the ground.
    std::vector<bool> watered(static_cast<size_t>(std::max(0, pat.width)) * static_cast<size_t>(std::max(0, pat.height)), false);
    auto fill = [&](int x, int y, float depth) {
        const int dug = filled_mask(pat, ground - 1, x, y);
        if (!dug) return;
        watered[static_cast<size_t>(y) * static_cast<size_t>(pat.width) + static_cast<size_t>(x)] = true;
        const float hts[4] = {h.at(x, y) - depth, h.at(x + 1, y) - depth, h.at(x + 1, y + 1) - depth, h.at(x, y + 1) - depth};
        add_tile(s, static_cast<float>(x), static_cast<float>(y), hts, up, 15 & ~dug);
    };
    for (const LotPool& p : ground_info.pools) {
        const int x0 = static_cast<int>(std::lround(p.x)), y0 = static_cast<int>(std::lround(p.y));
        for (int x = x0; x < x0 + p.x_size && x < pat.width; ++x) {
            for (int y = y0; y < y0 + p.y_size && y < pat.height; ++y) {
                if (x >= 0 && y >= 0) fill(x, y, p.depth);
            }
        }
    }
    // Pool tiles no pool record covers (dug since the lot was saved).
    if (ground > 0) {
        std::unordered_set<uint16_t> pool_floors;
        for (const auto& e : arch.floor_map.entries) {
            if (e.value.find("pool") != std::string::npos) pool_floors.insert(e.id);
        }
        for (int x = 0; x < pat.width && !pool_floors.empty(); ++x) {
            for (int y = 0; y < pat.height; ++y) {
                if (watered[static_cast<size_t>(y) * static_cast<size_t>(pat.width) + static_cast<size_t>(x)]) continue;
                if (pool_floors.contains(pat.u16(ground - 1, x, y, 0))) fill(x, y, LotPool{}.depth);
            }
        }
    }
    return s;
}

} // namespace genie
