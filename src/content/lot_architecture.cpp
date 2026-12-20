#include "content/lot_architecture.h"

#include "content/binary_reader.h"
#include "content/lot_roof.h"
#include "content/property_set.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <unordered_set>

namespace genie {
namespace {

constexpr uint32_t kLocalGroup = 0xFFFFFFFF;

// Every lot resource starts with a 64-byte header, then its own type id, a
// version and the C++ class name it was saved from.
bool read_block_header(BinaryReader& r, uint32_t type, const char* block, std::string& error)
{
    r.skip(64);
    const uint32_t id = r.u32();
    r.u32(); // version
    const std::string name = r.var_string();
    if (!r.ok() || id != type || name != block) {
        error = std::format("not a {} resource", block);
        return false;
    }
    return true;
}

std::optional<std::vector<uint8_t>> read_local(const DbpfPackage& package, uint32_t type, uint32_t instance, std::string& error)
{
    const DbpfEntry* entry = package.find(ResourceKey{type, kLocalGroup, instance, 0});
    if (!entry) {
        error = std::format("lot has no resource {:08X}:{:X}", type, instance);
        return std::nullopt;
    }
    return package.read(*entry, error);
}

bool is_hex_guid(const std::string& s)
{
    if (s.empty() || s.size() > 8) return false;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

} // namespace

const std::string* StringMap::find(uint16_t id) const
{
    for (const auto& e : entries) {
        if (e.id == id) return &e.value;
    }
    return nullptr;
}

std::optional<StringMap> StringMap::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (!read_block_header(r, type_ids::LotStringMap, "cStringMap", error)) return std::nullopt;
    const uint32_t count = r.u32();
    if (!r.ok() || count > r.remaining()) {
        error = "string map is truncated";
        return std::nullopt;
    }
    StringMap map;
    map.entries.reserve(count);
    for (uint32_t i = 0; i < count && r.ok(); ++i) {
        Entry e;
        e.value = r.var_string();
        e.id = r.u16();
        r.u32();
        map.entries.push_back(std::move(e));
    }
    if (!r.ok()) {
        error = "string map is truncated";
        return std::nullopt;
    }
    return map;
}

const uint8_t* Array3D::cell(int level, int x, int y) const
{
    if (level < 0 || level >= depth || x < 0 || x >= width || y < 0 || y >= height) return nullptr;
    const size_t index = (static_cast<size_t>(level) * width + x) * height + y;
    return data.data() + index * element_size;
}

float Array3D::f32(int level, int x, int y) const
{
    const uint8_t* p = cell(level, x, y);
    float v = 0;
    if (p && element_size >= 4) std::memcpy(&v, p, 4);
    return v;
}

uint16_t Array3D::u16(int level, int x, int y, int component) const
{
    const uint8_t* p = cell(level, x, y);
    if (!p || element_size < static_cast<size_t>(component + 1) * 2) return 0;
    return static_cast<uint16_t>(p[component * 2] | (p[component * 2 + 1] << 8));
}

std::optional<Array3D> Array3D::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (!read_block_header(r, type_ids::Lot3DArray, "c3DArray", error)) return std::nullopt;
    Array3D a;
    a.width = r.i32();
    a.height = r.i32();
    a.depth = r.i32();
    if (!r.ok() || a.width < 0 || a.height < 0 || a.depth < 0 || a.width > 4096 || a.height > 4096 || a.depth > 64) {
        error = "3D array has bad dimensions";
        return std::nullopt;
    }
    const size_t cells = static_cast<size_t>(a.width) * a.height * a.depth;
    if (cells > 0) {
        // The element type isn't stored; it follows from the data size.
        a.element_size = r.remaining() / cells;
        if (a.element_size == 0) {
            error = "3D array is truncated";
            return std::nullopt;
        }
        a.data.assign(data.begin() + static_cast<std::ptrdiff_t>(r.pos()),
            data.begin() + static_cast<std::ptrdiff_t>(r.pos() + cells * a.element_size));
    }
    return a;
}

std::optional<WallGraph> WallGraph::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (!read_block_header(r, type_ids::LotWallGraph, "cWallGraph", error)) return std::nullopt;
    WallGraph g;
    r.i32();
    r.i32();
    g.base_floor = r.i32();
    g.width = r.i32();
    g.height = r.i32();
    g.floors = r.i32();
    r.i32();
    r.i32();
    const int32_t positions = r.i32();
    if (!r.ok() || positions < 0 || static_cast<size_t>(positions) * 16 > r.remaining()) {
        error = "wall graph is truncated";
        return std::nullopt;
    }
    g.positions.resize(static_cast<size_t>(positions));
    for (auto& p : g.positions) {
        p.id = r.i32();
        p.x = r.f32();
        p.y = r.f32();
        p.level = r.i32();
    }
    const int32_t rooms = r.i32();
    if (!r.ok() || rooms < 0 || static_cast<size_t>(rooms) * 4 > r.remaining()) {
        error = "wall graph is truncated";
        return std::nullopt;
    }
    g.rooms.resize(static_cast<size_t>(rooms));
    for (auto& room : g.rooms) room = r.i32();
    const int32_t lines = r.i32();
    if (!r.ok() || lines < 0 || static_cast<size_t>(lines) * 20 > r.remaining()) {
        error = "wall graph is truncated";
        return std::nullopt;
    }
    g.lines.resize(static_cast<size_t>(lines));
    for (auto& l : g.lines) {
        l.layer = r.i32();
        l.from = r.i32();
        l.room1 = r.i32();
        l.to = r.i32();
        l.room2 = r.i32();
    }
    if (!r.ok()) {
        error = "wall graph is truncated";
        return std::nullopt;
    }
    return g;
}

std::optional<WallLayer> WallLayer::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (!read_block_header(r, type_ids::LotWallLayer, "cWallLayer", error)) return std::nullopt;
    const int32_t count = r.i32();
    if (!r.ok() || count < 0 || static_cast<size_t>(count) * 12 > r.remaining()) {
        error = "wall layer is truncated";
        return std::nullopt;
    }
    WallLayer layer;
    for (int32_t i = 0; i < count; ++i) {
        Entry e;
        e.id = r.i32();
        e.type = r.i32();
        e.pattern1 = r.u16();
        e.pattern2 = r.u16();
        layer.walls[e.id] = e;
    }
    return layer;
}

std::optional<std::vector<RoofEntry>> RoofEntry::parse_all(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    r.skip(64);
    const uint32_t id = r.u32();
    const uint32_t version = r.u32();
    const int32_t count = r.i32();
    const size_t size = 36 + (version >= 2 ? 4 : 0) + (version >= 3 ? 4 : 0);
    if (!r.ok() || id != type_ids::LotRoof || count < 0 || static_cast<size_t>(count) * size > r.remaining()) {
        error = "not a roof resource";
        return std::nullopt;
    }
    std::vector<RoofEntry> out(static_cast<size_t>(count));
    for (RoofEntry& e : out) {
        e.id = r.i32();
        e.x_from = r.f32();
        e.y_from = r.f32();
        e.level_from = r.i32();
        e.x_to = r.f32();
        e.y_to = r.f32();
        e.level_to = r.i32();
        e.type = r.i32();
        e.pattern = r.u32();
        if (version >= 2) e.angle = r.f32();
        if (version >= 3) e.style = r.i32();
    }
    return out;
}

std::optional<LotArchitecture> LotArchitecture::load(const DbpfPackage& package, std::string& error)
{
    LotArchitecture arch;
    auto map = read_local(package, type_ids::LotStringMap, lot_instances::FloorMap, error);
    auto floor_map = map ? StringMap::parse(*map, error) : std::nullopt;
    if (!floor_map) return std::nullopt;
    auto pat = read_local(package, type_ids::Lot3DArray, lot_instances::FloorPatterns, error);
    auto patterns = pat ? Array3D::parse(*pat, error) : std::nullopt;
    if (!patterns) return std::nullopt;
    auto elev = read_local(package, type_ids::Lot3DArray, lot_instances::Elevation, error);
    auto elevation = elev ? Array3D::parse(*elev, error) : std::nullopt;
    if (!elevation) return std::nullopt;

    if (patterns->element_size != 8 || elevation->element_size != 4 || patterns->width + 1 != elevation->width ||
        patterns->height + 1 != elevation->height || patterns->depth != elevation->depth) {
        error = "floor patterns and elevation don't match";
        return std::nullopt;
    }
    arch.floor_map = std::move(*floor_map);
    arch.floor_patterns = std::move(*patterns);
    arch.elevation = std::move(*elevation);

    std::string roof_error;
    auto roofs = read_local(package, type_ids::LotRoof, lot_instances::Roof, roof_error);
    if (auto entries = roofs ? RoofEntry::parse_all(*roofs, roof_error) : std::nullopt) arch.roofs = std::move(*entries);

    std::string& werr = arch.walls_error;
    auto graph = read_local(package, type_ids::LotWallGraph, lot_instances::WallGraph, werr);
    auto wall_graph = graph ? WallGraph::parse(*graph, werr) : std::nullopt;
    if (!wall_graph) return arch;
    arch.base_floor = wall_graph->base_floor;
    auto layer = read_local(package, type_ids::LotWallLayer, lot_instances::WallLayer, werr);
    auto wall_layer = layer ? WallLayer::parse(*layer, werr) : std::nullopt;
    auto wmap = read_local(package, type_ids::LotStringMap, lot_instances::WallMap, werr);
    auto wall_map = wmap ? StringMap::parse(*wmap, werr) : std::nullopt;
    if (!wall_layer || !wall_map) return arch;
    arch.wall_graph = std::move(*wall_graph);
    arch.wall_layer = std::move(*wall_layer);
    arch.wall_map = std::move(*wall_map);
    return arch;
}

std::string floor_material_name(const std::string& value, const std::function<const std::string*(uint32_t)>& catalog)
{
    if (is_hex_guid(value)) {
        const std::string* m = catalog ? catalog(static_cast<uint32_t>(std::stoul(value, nullptr, 16))) : nullptr;
        return m && !m->empty() ? *m : kFloorFallbackMaterial;
    }
    return value.starts_with("floor_") ? value : "floor_" + value;
}

std::string wall_material_name(const std::string& value, const std::function<const std::string*(uint32_t)>& catalog)
{
    // Coverings the game names directly rather than through the catalog.
    static const std::pair<const char*, const char*> builtins[] = {
        {"blank", kWallFallbackMaterial},
        {"deckskirtminimal", ""},
        {"foundationbrick", "wall_brick_base"},
        {"deckredwood", "wall_deckredwoodb_base"},
        {"wall_poolroundedlipblue", "wall_poolroundedlipblue_base"},
    };
    for (const auto& [name, material] : builtins) {
        if (value == name) return material;
    }
    if (is_hex_guid(value)) {
        const std::string* m = catalog ? catalog(static_cast<uint32_t>(std::stoul(value, nullptr, 16))) : nullptr;
        return m && !m->empty() ? *m : kWallFallbackMaterial;
    }
    return (value.starts_with("wall_") ? value : "wall_" + value) + "_base";
}

std::vector<LotMesh> build_floors(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of,
    int only_level)
{
    const Array3D& pat = arch.floor_patterns;
    const Array3D& elev = arch.elevation;
    std::vector<LotMesh> out;
    std::unordered_map<std::string, size_t> by_material;
    std::unordered_map<uint16_t, std::string> pattern_material;
    for (const auto& e : arch.floor_map.entries) pattern_material[e.id] = material_of(e.value);

    auto geometry = [&](const std::string& material) -> LotMesh& {
        auto [it, added] = by_material.try_emplace(material, out.size());
        if (added) out.push_back(LotMesh{material, {}, {}});
        return out[it->second];
    };
    auto add_vertex = [](LotMesh& g, const float p[3], const float n[3], float u, float v) {
        g.vertices.insert(g.vertices.end(), {p[0], p[1], p[2], n[0], n[1], n[2], u, v});
    };

    float pos[5][3];
    float uv[5][2];
    const float up[3] = {0, 0, 1};

    auto add_triangle = [&](uint16_t pattern, int a, int b, int c) {
        auto it = pattern_material.find(pattern);
        if (it == pattern_material.end()) return;
        LotMesh& g = geometry(it->second);
        const uint32_t base = static_cast<uint32_t>(g.vertices.size() / 8);
        for (int k : {a, b, c}) add_vertex(g, pos[k], up, uv[k][0], uv[k][1]);
        g.indices.insert(g.indices.end(), {base, base + 1, base + 2});
    };
    // A vertical strip under the edge from -> to, showing the floor's thickness.
    auto add_edge = [&](int from, int to) {
        LotMesh& g = geometry(kFloorEdgeMaterial);
        const uint32_t base = static_cast<uint32_t>(g.vertices.size() / 8);
        const float dx = pos[to][0] - pos[from][0], dy = pos[to][1] - pos[from][1];
        const float len = std::sqrt(dx * dx + dy * dy);
        const float n[3] = {len > 0 ? dy / len : 0, len > 0 ? -dx / len : 0, 0};
        float lo_from[3] = {pos[from][0], pos[from][1], pos[from][2] - kFloorThickness};
        float lo_to[3] = {pos[to][0], pos[to][1], pos[to][2] - kFloorThickness};
        add_vertex(g, pos[from], n, 0, 1);
        add_vertex(g, pos[to], n, 1, 1);
        add_vertex(g, lo_to, n, 1, 0);
        add_vertex(g, lo_from, n, 0, 0);
        g.indices.insert(g.indices.end(), {base, base + 1, base + 2, base + 2, base + 3, base});
    };

    // Pattern components: x, y, z, w = triangles on the tile's -x, +y, +x, -y sides.
    enum { X = 0, Y = 1, Z = 2, W = 3 };
    for (int level = 0; level < pat.depth; ++level) {
        if (only_level >= 0 && level != only_level) continue;
        const bool above_ground = level > -arch.base_floor;
        for (int x = 0; x < pat.width; ++x) {
            for (int y = 0; y < pat.height; ++y) {
                const uint16_t p[4] = {pat.u16(level, x, y, X), pat.u16(level, x, y, Y), pat.u16(level, x, y, Z), pat.u16(level, x, y, W)};
                const int filled = (p[W] ? 1 : 0) | (p[Z] ? 2 : 0) | (p[Y] ? 4 : 0) | (p[X] ? 8 : 0);
                if (!filled) continue;

                const float fx = static_cast<float>(x), fy = static_cast<float>(y);
                const float e[4] = {elev.f32(level, x, y), elev.f32(level, x + 1, y), elev.f32(level, x + 1, y + 1), elev.f32(level, x, y + 1)};
                const float corners[4][2] = {{fx, fy}, {fx + 1, fy}, {fx + 1, fy + 1}, {fx, fy + 1}};
                for (int k = 0; k < 4; ++k) {
                    pos[k][0] = corners[k][0];
                    pos[k][1] = corners[k][1];
                    pos[k][2] = e[k];
                    uv[k][0] = corners[k][1];
                    uv[k][1] = corners[k][0];
                }
                pos[4][0] = fx + 0.5f;
                pos[4][1] = fy + 0.5f;
                pos[4][2] = (e[0] + e[1] + e[2] + e[3]) / 4;
                uv[4][0] = fy + 0.5f;
                uv[4][1] = fx + 0.5f;

                if (p[W]) add_triangle(p[W], 1, 0, 4);
                if (p[Z]) add_triangle(p[Z], 2, 1, 4);
                if (p[Y]) add_triangle(p[Y], 3, 2, 4);
                if (p[X]) add_triangle(p[X], 0, 3, 4);

                if (!above_ground) continue;
                // Diagonal tiles: an edge where a filled triangle meets an empty one.
                if (filled != 15) {
                    for (int tri = 0; tri < 4; ++tri) {
                        if (!(filled & (1 << tri))) continue;
                        if (!(filled & (1 << ((tri + 1) & 3)))) add_edge((tri + 1) & 3, 4);
                        if (!(filled & (1 << ((tri + 3) & 3)))) add_edge(4, tri & 3);
                    }
                }
                // Tile sides with no floor beyond them.
                if (y > 0 && (filled & 1) && pat.u16(level, x, y - 1, Y) == 0) add_edge(0, 1);
                if (x < pat.width - 1 && (filled & 2) && pat.u16(level, x + 1, y, X) == 0) add_edge(1, 2);
                if (y < pat.height - 1 && (filled & 4) && pat.u16(level, x, y + 1, W) == 0) add_edge(2, 3);
                if (x > 0 && (filled & 8) && pat.u16(level, x - 1, y, Z) == 0) add_edge(3, 0);
            }
        }
    }
    return out;
}

namespace {

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }

bool is_fence(int32_t type) { return static_cast<uint32_t>(type) > 255; }

bool is_deck(int32_t type)
{
    return type == WallLayer::Deck || type == WallLayer::Deck2 || type == WallLayer::Deck3 || type == WallLayer::DeckInvis;
}

// Thick walls have two faces and a top; thin ones (deck skirts) are one surface.
bool is_thick(const WallLayer::Entry& e)
{
    if (is_fence(e.type)) return e.pattern1 != 0xFFFF || e.pattern2 != 0xFFFF;
    switch (e.type) {
    case WallLayer::Normal:
    case WallLayer::Roof:
    case WallLayer::Foundation:
    case WallLayer::Pool:
    case 300: // fence-style wall
        return true;
    default:
        return false;
    }
}

} // namespace

std::vector<LotMesh> build_walls(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of,
    const std::vector<WallOpening>& openings, std::vector<bool>* cut, const std::function<WallHeights(size_t)>& height_of)
{
    if (cut) cut->assign(openings.size(), false);
    const WallGraph& graph = arch.wall_graph;
    const Array3D& elev = arch.elevation;
    std::vector<LotMesh> out;
    if (graph.lines.empty() || elev.depth == 0) return out;

    const RoofCollection roofs(arch.roofs, elev, arch.base_floor);
    std::unordered_map<int32_t, const WallGraph::Position*> positions;
    for (const auto& p : graph.positions) positions[p.id] = &p;
    auto position = [&](int32_t id) -> const WallGraph::Position* {
        auto it = positions.find(id);
        return it == positions.end() ? nullptr : it->second;
    };
    auto layer_of = [&](const WallGraph::Line& line) {
        auto it = arch.wall_layer.walls.find(line.layer);
        return it != arch.wall_layer.walls.end() ? it->second : WallLayer::Entry{line.layer, WallLayer::ThinFence, 0xFFFF, 0xFFFF};
    };
    std::unordered_map<uint16_t, std::string> pattern_material;
    for (const auto& e : arch.wall_map.entries) {
        std::string m = material_of(e.value);
        if (!m.empty()) pattern_material[e.id] = std::move(m);
    }

    // Where thick walls meet, each wall's faces are lengthened or shortened
    // so the corners close: per wall end, how far its left and right faces
    // reach past the junction point.
    struct Member {
        size_t line = 0;
        float left = 0, right = 0;
    };
    std::unordered_map<int32_t, std::vector<Member>> junctions;
    constexpr float kInf = std::numeric_limits<float>::infinity();
    auto join = [&](int32_t junction, size_t index, bool incoming) {
        std::vector<Member>& members = junctions[junction];
        Member m{index, 0, 0};
        const WallGraph::Line& line = graph.lines[index];
        const WallGraph::Position* p = position(junction);
        const WallGraph::Position* far = position(incoming ? line.from : line.to);
        if (!members.empty() && p && far) {
            float ix = p->x - far->x, iy = p->y - far->y;
            const float il = std::sqrt(ix * ix + iy * iy);
            if (il > 0) ix /= il, iy /= il;
            m.left = m.right = kInf;
            const size_t count = members.size();
            for (size_t k = 0; k < count; ++k) {
                Member& other = members[k];
                const WallGraph::Line& ol = graph.lines[other.line];
                const bool other_out = ol.from == junction;
                const WallGraph::Position* to = position(other_out ? ol.to : ol.from);
                if (!to) continue;
                float ox = to->x - p->x, oy = to->y - p->y;
                const float ol_len = std::sqrt(ox * ox + oy * oy);
                if (ol_len > 0) ox /= ol_len, oy /= ol_len;
                const float dot = std::clamp(ix * ox + iy * oy, -1.0f, 1.0f);
                if (dot > 0.9999f && count == 1) {
                    // Straight on: nothing to adjust.
                    m.left = m.right = 0;
                    break;
                }
                const float cross = ix * oy - iy * ox;
                const float angle = std::acos(dot) * (cross < 0 ? -1.0f : 1.0f) / 2;
                const float extent = std::clamp(kWallThickness * std::tan(angle), -1.0f, 1.0f);
                const float sign = incoming ? 1.0f : -1.0f;
                m.left = std::min(extent * sign, m.left);
                m.right = std::min(-extent * sign, m.right);
                if (count == 1) other.left = other.right = kInf;
                const float other_sign = other_out ? 1.0f : -1.0f;
                other.left = std::min(extent * other_sign, other.left);
                other.right = std::min(-extent * other_sign, other.right);
            }
            if (m.left == kInf) m.left = 0;
            if (m.right == kInf) m.right = 0;
        }
        members.push_back(m);
    };
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const WallGraph::Line& line = graph.lines[i];
        if (!position(line.from) || !position(line.to) || !is_thick(layer_of(line))) continue;
        join(line.from, i, false);
        join(line.to, i, true);
    }
    // Where a wall standing taller meets one cut lower (walls down, cutaway)
    // at a corner, the taller one ends square across the whole corner and the
    // lower one stops at its face, as in the game: a mitred corner would leave
    // the taller wall's slanted end showing above the lower one.
    std::unordered_set<uint64_t> squared; // (junction, line) pairs given square ends
    if (height_of) {
        auto end_of = [&](size_t l, int32_t junction) {
            const WallHeights h = height_of(l);
            if (h.left_out()) return -1e9f;
            const float v = graph.lines[l].from == junction ? h.from : h.to;
            return v < 0 ? 1e9f : v;
        };
        auto away = [&](size_t l, int32_t junction, float& x, float& y) {
            const WallGraph::Line& ln = graph.lines[l];
            const WallGraph::Position* a = position(junction);
            const WallGraph::Position* b = position(ln.from == junction ? ln.to : ln.from);
            if (!a || !b) return false;
            x = b->x - a->x, y = b->y - a->y;
            const float d = std::sqrt(x * x + y * y);
            if (d <= 0) return false;
            x /= d, y /= d;
            return true;
        };
        for (auto& [junction, members] : junctions) {
            if (members.size() != 2) continue;
            Member& a = members[0];
            Member& b = members[1];
            float ax = 0, ay = 0, bx = 0, by = 0;
            if (!away(a.line, junction, ax, ay) || !away(b.line, junction, bx, by) || std::abs(ax * bx + ay * by) > 0.2f) continue;
            const float ha = end_of(a.line, junction), hb = end_of(b.line, junction);
            if (std::abs(ha - hb) < 1e-3f || std::min(ha, hb) < 0) continue;
            Member& tall = ha > hb ? a : b;
            Member& low = ha > hb ? b : a;
            tall.left = tall.right = kWallThickness;
            low.left = low.right = -kWallThickness;
            squared.insert((static_cast<uint64_t>(static_cast<uint32_t>(junction)) << 32) | tall.line);
            squared.insert((static_cast<uint64_t>(static_cast<uint32_t>(junction)) << 32) | low.line);
        }
    }
    auto is_squared = [&](int32_t junction, size_t line) {
        return squared.contains((static_cast<uint64_t>(static_cast<uint32_t>(junction)) << 32) | line);
    };
    auto member = [&](int32_t junction, size_t line) -> Member {
        for (const Member& m : junctions[junction]) {
            if (m.line == line) return {m.line, m.left == kInf ? 0 : m.left, m.right == kInf ? 0 : m.right};
        }
        return {line, 0, 0};
    };

    // Floor heights at wall graph points (tile corners), per level.
    auto corner = [&](int level, float x, float y) {
        const int cx = std::clamp(static_cast<int>(x), 0, elev.width - 1);
        const int cy = std::clamp(static_cast<int>(y), 0, elev.height - 1);
        return elev.f32(level, cx, cy);
    };
    auto interp = [&](int level, float x, float y) {
        const int x0 = std::clamp(static_cast<int>(x), 0, elev.width - 1), y0 = std::clamp(static_cast<int>(y), 0, elev.height - 1);
        const int x1 = std::min(elev.width - 1, x0 + 1), y1 = std::min(elev.height - 1, y0 + 1);
        const float fx = x - std::floor(x), fy = y - std::floor(y);
        const float a = elev.f32(level, x0, y0) + (elev.f32(level, x1, y0) - elev.f32(level, x0, y0)) * fx;
        const float b = elev.f32(level, x0, y1) + (elev.f32(level, x1, y1) - elev.f32(level, x0, y1)) * fx;
        return a + (b - a) * fy;
    };

    std::unordered_map<std::string, size_t> by_material;
    auto mesh = [&](const std::string& material) -> LotMesh& {
        auto [it, added] = by_material.try_emplace(material, out.size());
        if (added) out.push_back(LotMesh{material, {}, {}});
        return out[it->second];
    };
    // Adds vertices with one normal and the given triangles (indices into `verts`).
    auto add = [](LotMesh& m, const V3* verts, const float (*uvs)[2], size_t n, V3 normal, std::initializer_list<uint32_t> tris) {
        const uint32_t base = static_cast<uint32_t>(m.vertices.size() / 8);
        for (size_t k = 0; k < n; ++k) {
            m.vertices.insert(m.vertices.end(), {verts[k].x, verts[k].y, verts[k].z, normal.x, normal.y, normal.z, uvs[k][0], uvs[k][1]});
        }
        for (uint32_t t : tris) m.indices.push_back(base + t);
    };

    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const WallGraph::Line& line = graph.lines[i];
        const WallGraph::Position* from = position(line.from);
        const WallGraph::Position* to = position(line.to);
        if (!from || !to) continue;
        const int level = from->level - arch.base_floor;
        if (level < 0 || level >= elev.depth) continue;
        const WallHeights wanted = height_of ? height_of(i) : WallHeights{};
        if (wanted.left_out()) continue;
        const bool lowered = wanted.from > 0 || wanted.to > 0;
        // How tall the wall may stand, from its start (0) to its end (1).
        auto wanted_at = [&](float t) {
            const float a = wanted.from < 0 ? 1e6f : wanted.from, b = wanted.to < 0 ? 1e6f : wanted.to;
            return a + (b - a) * t;
        };
        const WallLayer::Entry layer = layer_of(line);
        const bool roof_wall = layer.type == WallLayer::Roof;
        bool half = false;
        if (is_fence(layer.type)) {
            if (layer.pattern1 == 0xFFFF && layer.pattern2 == 0xFFFF) continue; // rail only
            half = true;
        }
        auto material = [&](uint16_t pattern) -> const std::string* {
            if (pattern == 0xFFFF) return nullptr;
            auto it = pattern_material.find(pattern);
            return it == pattern_material.end() ? nullptr : &it->second;
        };
        const std::string* left = material(layer.pattern1);
        const std::string* right = material(layer.pattern2);
        const bool thick = is_thick(layer);
        if (!left && !right && !thick) continue;

        const float mx = (from->x + to->x) / 2, my = (from->y + to->y) / 2;
        V3 w[6];
        w[0] = {from->x, from->y, corner(level, from->x, from->y)};
        w[1] = {mx, my, interp(level, mx, my)};
        w[2] = {to->x, to->y, corner(level, to->x, to->y)};
        const bool top_level = level + 1 >= elev.depth;
        auto upper = [&](const V3& bottom, bool exact, float t) {
            float h = top_level ? bottom.z + kWallHeight : (exact ? corner(level + 1, bottom.x, bottom.y) : interp(level + 1, bottom.x, bottom.y));
            // Gable walls rise to the roof above them, stopping just under it.
            if (roof_wall) h = std::max(roofs.height_at(bottom.x, bottom.y, from->level, h, kWallThickness * 2.5f), bottom.z);
            else if (half) h = std::min(h, bottom.z + 1.0f);
            if (lowered) h = std::max(std::min(h, bottom.z + wanted_at(t)), bottom.z);
            return V3{bottom.x, bottom.y, h};
        };
        w[3] = upper(w[2], true, 1.0f);
        w[4] = upper(w[1], false, 0.5f);
        w[5] = upper(w[0], true, 0.0f);
        // The height the wall would stand at a point, before any lowering.
        auto upper_full = [&](const V3& bottom) {
            float h = top_level ? bottom.z + kWallHeight : interp(level + 1, bottom.x, bottom.y);
            if (half) h = std::min(h, bottom.z + 1.0f);
            return h;
        };

        const float v_start = (w[5].z - w[0].z) / kWallHeight;
        const float v_mid = (w[4].z - w[1].z) / kWallHeight;
        const float v_end = (w[3].z - w[2].z) / kWallHeight;
        // Wallpaper is anchored to the top of a full wall, and to the bottom
        // of half walls and gables.
        const bool bottom = half || roof_wall || lowered;
        float uv[6][2] = {
            {0, bottom ? 1 : v_start}, {0.5f, bottom ? 1 : v_mid}, {1, bottom ? 1 : v_end},
            {1, bottom ? 1 - v_end : 0}, {0.5f, bottom ? 1 - v_mid : 0}, {0, bottom ? 1 - v_start : 0},
        };
        if (!thick && is_deck(layer.type)) {
            // Deck skirts stop under the deck's floor.
            const float drop = kFloorThickness - 0.001f;
            for (int k = 3; k < 6; ++k) {
                w[k].z -= drop;
                uv[k][1] += drop / kWallHeight;
            }
        }

        float dx = to->x - from->x, dy = to->y - from->y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0) continue;
        dx /= len;
        dy /= len;
        const V3 dir{dx, dy, 0};
        const V3 left_n{dy, -dx, 0};
        const V3 right_n{-dy, dx, 0};

        V3 r[6];
        for (int k = 0; k < 6; ++k) r[k] = w[k];
        V3 top_centers[2];
        // Where a sloping (cutaway) top falls: from the shorter face's mitred
        // end at the start to the shorter face's end at the finish.
        const bool sloped = thick && lowered && std::abs(wanted_at(0) - wanted_at(1)) > 1e-4f;
        float slope_a0 = 0, slope_run = len;
        if (sloped) {
            const Member fm = member(line.from, i), tm = member(line.to, i);
            slope_a0 = std::max({0.0f, -fm.left, -fm.right});
            const float a1 = std::max({0.0f, -tm.left, -tm.right});
            slope_run = std::max(len - slope_a0 - a1, 1e-3f);
        }
        auto slope_t = [&](float along) { return std::clamp((along - slope_a0) / slope_run, 0.0f, 1.0f); };
        if (thick) {
            const Member fm = member(line.from, i);
            const Member tm = member(line.to, i);
            const V3 off_l = left_n * kWallThickness, off_r = right_n * kWallThickness;
            const V3 l_start = off_l + dir * -fm.left, r_start = off_r + dir * -fm.right;
            const V3 l_end = off_l + dir * tm.left, r_end = off_r + dir * tm.right;
            const V3 center_start = w[5], center_end = w[3];
            const V3 l_off[6] = {l_start, off_l, l_end, l_end, off_l, l_start};
            const V3 r_off[6] = {r_start, off_r, r_end, r_end, off_r, r_start};
            for (int k = 0; k < 6; ++k) {
                r[k] = w[k] + r_off[k];
                w[k] = w[k] + l_off[k];
            }
            // A square end needs no corner piece from the junction point.
            top_centers[0] = is_squared(line.from, i) ? (w[5] + r[5]) * 0.5f : center_start;
            top_centers[1] = is_squared(line.to, i) ? (w[3] + r[3]) * 0.5f : center_end;
            // A sloped (cutaway) top is one plane through the wall: both faces
            // fall alike, by where they are along the wall. Their mitred corners
            // reach different lengths, so taking each face's ends as the wall's
            // ends would tilt the slope of the longer (outside) face. The slope
            // starts where the shorter face's end is, so the top stays level
            // across the corner.
            if (sloped) {
                auto level_at = [&](V3& top, const V3& foot, float along, float full) {
                    top.z = std::max(std::min(full, foot.z + wanted_at(slope_t(along))), foot.z);
                };
                const float full5 = upper_full(w[0]), full4 = upper_full(w[1]), full3 = upper_full(w[2]);
                level_at(w[5], w[0], -fm.left, full5);
                level_at(r[5], r[0], -fm.right, full5);
                level_at(w[4], w[1], len / 2, full4);
                level_at(r[4], r[1], len / 2, full4);
                level_at(w[3], w[2], len + tm.left, full3);
                level_at(r[3], r[2], len + tm.right, full3);
            }
        }

        // Door and window holes in this wall: (along the wall from its start, bottom, top).
        struct Hole {
            float s0, s1, z0, z1;
        };
        std::vector<Hole> holes;
        std::vector<std::pair<float, bool>> hole_sides; // where an opening really ends, and which way its side faces
        const float fa = w[0].z, fb = w[2].z;
        const float full_a = upper_full(w[0]), full_b = upper_full(w[2]);
        const float ta = sloped ? std::max(std::min(full_a, fa + wanted_at(0)), fa) : w[5].z;
        const float tb = sloped ? std::max(std::min(full_b, fb + wanted_at(1)), fb) : w[3].z;
        // A lowered wall's top may slope (cutaway): holes are cut under it all the same.
        const bool flat = std::abs(fa - fb) < 0.05f && (lowered || std::abs(ta - tb) < 0.05f);
        const float top_max = std::max(ta, tb);
        auto top_at = [&](float along) {
            if (!sloped) return ta + (tb - ta) * std::clamp(along / len, 0.0f, 1.0f);
            const float u = std::clamp(along / len, 0.0f, 1.0f);
            const float foot = fa + (fb - fa) * u, full = full_a + (full_b - full_a) * u;
            return std::max(std::min(full, foot + wanted_at(slope_t(along))), foot);
        };
        auto v_of = [&](float z) { return bottom ? 1 - (z - fa) / kWallHeight : (ta - z) / kWallHeight; };
        if (thick && !roof_wall && flat && !openings.empty()) {
            for (size_t k = 0; k < openings.size(); ++k) {
                const WallOpening& o = openings[k];
                auto along = [&](const float* p) { return (p[0] - from->x) * dx + (p[1] - from->y) * dy; };
                auto across = [&](const float* p) { return (p[0] - from->x) * dy - (p[1] - from->y) * dx; };
                if (std::abs(across(o.a)) > 0.05f || std::abs(across(o.b)) > 0.05f) continue; // not on this wall line
                float rs0 = along(o.a), rs1 = along(o.b);
                bool e0 = o.edge_a, e1 = o.edge_b;
                if (rs0 > rs1) {
                    std::swap(rs0, rs1);
                    std::swap(e0, e1);
                }
                const float s0 = std::clamp(rs0, 0.0f, len), s1 = std::clamp(rs1, 0.0f, len);
                const float z0 = std::max(o.z0, std::max(fa, fb)), z1 = std::min(o.z1, lowered ? top_max : std::min(ta, tb));
                if (s1 - s0 <= 0.01f || z1 - z0 <= 0.05f) continue;
                holes.push_back({s0, s1, z0, z1});
                if (cut && k < cut->size()) (*cut)[k] = true;
                // Side faces only at the opening's real ends, not where this wall piece clips it.
                if (e0 && rs0 >= 0) hole_sides.emplace_back(s0, true);
                if (e1 && rs1 <= len) hole_sides.emplace_back(s1, false);
            }
        }

        if (!holes.empty()) {
            const V3 start{from->x, from->y, 0};
            const Member fm = member(line.from, i);
            const Member tm = member(line.to, i);
            // One face split into a grid at the holes' edges, keeping the cells outside them.
            auto face = [&](const std::string& material, V3 offset, V3 normal, float start_ext, float end_ext, bool flip_u) {
                const float length = len + start_ext + end_ext;
                if (length < 1e-3f) return;
                std::vector<float> ss{0, length}, zs{fa, top_max};
                for (const Hole& h : holes) {
                    for (float v : {h.s0 + start_ext, h.s1 + start_ext}) {
                        if (v > 0 && v < length) ss.push_back(v);
                    }
                    zs.push_back(h.z0);
                    zs.push_back(h.z1);
                }
                std::sort(ss.begin(), ss.end());
                std::sort(zs.begin(), zs.end());
                auto at = [&](float sv, float z) {
                    V3 p = start + dir * (sv - start_ext) + offset;
                    p.z = z;
                    return p;
                };
                for (size_t a = 0; a + 1 < ss.size(); ++a) {
                    for (size_t b = 0; b + 1 < zs.size(); ++b) {
                        const float s0 = ss[a], s1 = ss[a + 1], z0 = zs[b], z1 = zs[b + 1];
                        if (s1 - s0 < 1e-4f || z1 - z0 < 1e-4f || z0 < fa - 1e-4f || z1 > top_max + 1e-4f) continue;
                        const float ms = (s0 + s1) / 2 - start_ext, mz = (z0 + z1) / 2;
                        bool inside = false;
                        for (const Hole& h : holes) inside = inside || (ms > h.s0 && ms < h.s1 && mz > h.z0 && mz < h.z1);
                        if (inside) continue;
                        auto u = [&](float sv) { return flip_u ? (length - sv) : sv; };
                        // The cell, cut off where a sloping top passes through it.
                        auto under = [&](float sv, float z) { return top_at(sv - start_ext) - z; };
                        std::vector<std::pair<float, float>> poly{{s0, z0}, {s1, z0}, {s1, z1}, {s0, z1}}, kept;
                        for (size_t k = 0; k < poly.size(); ++k) {
                            const auto [sa, za] = poly[k];
                            const auto [sb, zb] = poly[(k + 1) % poly.size()];
                            const float fa_ = under(sa, za), fb_ = under(sb, zb);
                            if (fa_ >= -1e-5f) kept.emplace_back(sa, za);
                            if ((fa_ >= -1e-5f) != (fb_ >= -1e-5f)) {
                                const float t = fa_ / (fa_ - fb_);
                                kept.emplace_back(sa + (sb - sa) * t, za + (zb - za) * t);
                            }
                        }
                        if (kept.size() < 3) continue;
                        LotMesh& m = mesh(material);
                        const uint32_t base = static_cast<uint32_t>(m.vertices.size() / 8);
                        for (const auto& [sv, z] : kept) {
                            const V3 p = at(sv, z);
                            m.vertices.insert(m.vertices.end(), {p.x, p.y, p.z, normal.x, normal.y, normal.z, u(sv), v_of(z)});
                        }
                        for (uint32_t k = 1; k + 1 < kept.size(); ++k) m.indices.insert(m.indices.end(), {base, base + k, base + k + 1});
                    }
                }
            };
            const V3 off_l = left_n * kWallThickness;
            if (left) face(*left, off_l, left_n, fm.left, tm.left, false);
            if (right) face(*right, off_l * -1, right_n, fm.right, tm.right, true);

            // Line each hole through the wall's thickness, so nothing shows round a frame.
            if (const std::string* reveal = left ? left : right) {
                const float depth = 2 * kWallThickness / kWallHeight;
                auto at = [&](float sv, float z, float side) {
                    V3 p = start + dir * sv + off_l * side;
                    p.z = z;
                    return p;
                };
                for (const auto& [sv, forward] : hole_sides) {
                    for (const Hole& h : holes) {
                        if (sv < h.s0 - 1e-4f || sv > h.s1 + 1e-4f) continue;
                        const float z1 = std::min(h.z1, top_at(sv));
                        if (z1 <= h.z0 + 1e-4f) break;
                        const V3 q[4] = {at(sv, h.z0, 1), at(sv, h.z0, -1), at(sv, z1, -1), at(sv, z1, 1)};
                        const float quv[4][2] = {{0, 1}, {depth, 1}, {depth, 0}, {0, 0}};
                        add(mesh(*reveal), q, quv, 4, forward ? dir : dir * -1, {0, 1, 2, 2, 3, 0});
                        break;
                    }
                }
                for (const Hole& h : holes) {
                    const float w_ = h.s1 - h.s0;
                    const float quv[4][2] = {{0, 0}, {w_, 0}, {w_, depth}, {0, depth}};
                    const V3 top_q[4] = {at(h.s0, h.z1, 1), at(h.s1, h.z1, 1), at(h.s1, h.z1, -1), at(h.s0, h.z1, -1)};
                    // No lintel where the wall has been cut down through the opening.
                    if (h.z1 < std::min(top_at(h.s0), top_at(h.s1)) - 1e-3f) add(mesh(*reveal), top_q, quv, 4, V3{0, 0, -1}, {0, 1, 2, 2, 3, 0});
                    if (h.z0 > std::max(fa, fb) + 0.02f) {
                        const V3 bottom_q[4] = {at(h.s0, h.z0, 1), at(h.s1, h.z0, 1), at(h.s1, h.z0, -1), at(h.s0, h.z0, -1)};
                        add(mesh(*reveal), bottom_q, quv, 4, V3{0, 0, 1}, {0, 1, 2, 2, 3, 0});
                    }
                }
            }
        }

        // The top of the wall, from face to face; open over doorways the wall
        // has been cut down through.
        if (thick) {
            std::vector<std::pair<float, float>> gaps;
            for (const Hole& h : holes) {
                if (h.z1 >= std::min(top_at(h.s0), top_at(h.s1)) - 0.01f) gaps.emplace_back(h.s0, h.s1);
            }
            if (gaps.empty()) {
                const V3 top[8] = {w[5], w[4], w[3], r[3], r[4], r[5], top_centers[0], top_centers[1]};
                float top_uv[8][2];
                for (int k = 0; k < 8; ++k) {
                    top_uv[k][0] = 0;
                    top_uv[k][1] = top[k].y;
                }
                add(mesh(kWallTopMaterial), top, top_uv, 8, V3{0, 0, 1}, {1, 0, 4, 5, 4, 0, 2, 1, 3, 4, 3, 1, 7, 2, 3, 6, 5, 0});
            } else {
                std::sort(gaps.begin(), gaps.end());
                std::vector<std::pair<float, float>> solid;
                float at_s = 0;
                for (const auto& [g0, g1] : gaps) {
                    if (g0 > at_s + 1e-3f) solid.emplace_back(at_s, g0);
                    at_s = std::max(at_s, g1);
                }
                if (len > at_s + 1e-3f) solid.emplace_back(at_s, len);
                const V3 off_l = left_n * kWallThickness;
                auto edge = [&](float sv, float side) {
                    V3 p = V3{from->x, from->y, 0} + dir * sv + off_l * side;
                    p.z = top_at(sv);
                    return p;
                };
                for (const auto& [a, b] : solid) {
                    const V3 q[4] = {a <= 1e-3f ? w[5] : edge(a, 1), b >= len - 1e-3f ? w[3] : edge(b, 1), b >= len - 1e-3f ? r[3] : edge(b, -1),
                        a <= 1e-3f ? r[5] : edge(a, -1)};
                    float quv[4][2];
                    for (int k = 0; k < 4; ++k) {
                        quv[k][0] = 0;
                        quv[k][1] = q[k].y;
                    }
                    add(mesh(kWallTopMaterial), q, quv, 4, V3{0, 0, 1}, {1, 0, 2, 3, 2, 0});
                }
            }
        }

        // A sloped top was moved face by face after the UVs were set: each
        // face's wallpaper follows its own height, so its lines stay level.
        auto fit_top = [&](float (&face_uv)[6][2], const V3 (&face)[6]) {
            if (!sloped || !bottom) return;
            for (int k = 3; k < 6; ++k) face_uv[k][1] = 1 - (face[k].z - face[5 - k].z) / kWallHeight;
        };
        fit_top(uv, w);
        if (left && holes.empty()) add(mesh(*left), w, uv, 6, left_n, {0, 5, 4, 4, 1, 0, 1, 4, 3, 3, 2, 1});
        if (right && holes.empty()) {
            float ruv[6][2];
            std::memcpy(ruv, uv, sizeof(uv));
            ruv[0][0] = 1;
            ruv[2][0] = 0;
            ruv[3][0] = 0;
            ruv[5][0] = 1;
            fit_top(ruv, r);
            add(mesh(*right), r, ruv, 6, right_n, {0, 1, 4, 4, 5, 0, 1, 2, 3, 3, 4, 1});
        }

        // Close off the ends of walls that stop on their own, or that stand
        // taller than every wall they meet (walls down and cutaway).
        auto end_height = [&](size_t l, int32_t junction) {
            const WallHeights h = height_of(l);
            if (h.left_out()) return -1e9f;
            const float v = graph.lines[l].from == junction ? h.from : h.to;
            return v < 0 ? 1e9f : v;
        };
        auto open_end = [&](int32_t junction) {
            const auto& members = junctions[junction];
            if (members.size() <= 1) return true;
            if (!height_of) return false;
            const float mine = end_height(i, junction);
            for (const Member& m : members) {
                if (m.line != i && end_height(m.line, junction) >= mine - 1e-3f) return false;
            }
            return true;
        };
        // An end that shows is covered, either side of the wall's line, as
        // that side's face is. A taller wall squared off across a corner
        // shows its end where the lower wall's outside face runs on, so all
        // of it takes the covering of its own side away from the lower wall.
        auto outer_side = [&](int32_t junction) -> const std::string* {
            if (!is_squared(junction, i)) return nullptr;
            const WallGraph::Position* j = position(junction);
            for (const Member& m : junctions[junction]) {
                if (m.line == i || !j) continue;
                const WallGraph::Line& other = graph.lines[m.line];
                const WallGraph::Position* far = position(other.from == junction ? other.to : other.from);
                if (!far) continue;
                const float ox = far->x - j->x, oy = far->y - j->y;
                return ox * left_n.x + oy * left_n.y < 0 ? left : right;
            }
            return nullptr;
        };
        auto cap = [&](const V3 (&q)[4], const V3& normal, const std::string* first, const std::string* second, const std::string* whole) {
            // q: the bottom and top of the end, from one face (first's) to the other.
            const float bottom_v = (q[3].z - q[0].z) / kWallHeight;
            const float cap_u = 1 - kWallThickness * 2, mid_u = 1 - kWallThickness;
            if (whole) {
                const float uv[4][2] = {{cap_u, bottom_v}, {1, bottom_v}, {1, 0}, {cap_u, 0}};
                const V3 end[4] = {q[0], q[1], q[2], q[3]};
                add(mesh(*whole), end, uv, 4, normal, {0, 3, 2, 2, 1, 0});
                return;
            }
            const V3 c0 = (q[0] + q[1]) * 0.5f, c1 = (q[2] + q[3]) * 0.5f;
            if (first) {
                const V3 end[4] = {q[0], c0, c1, q[3]};
                const float uv[4][2] = {{cap_u, bottom_v}, {mid_u, bottom_v}, {mid_u, 0}, {cap_u, 0}};
                add(mesh(*first), end, uv, 4, normal, {0, 3, 2, 2, 1, 0});
            }
            if (second) {
                const V3 end[4] = {c0, q[1], q[2], c1};
                const float uv[4][2] = {{mid_u, bottom_v}, {1, bottom_v}, {1, 0}, {mid_u, 0}};
                add(mesh(*second), end, uv, 4, normal, {0, 3, 2, 2, 1, 0});
            }
        };
        if (thick) {
            if (open_end(line.to)) cap({w[2], r[2], r[3], w[3]}, dir, left, right, outer_side(line.to));
            if (open_end(line.from)) cap({r[0], w[0], w[5], r[5]}, dir * -1, right, left, outer_side(line.from));
        }
    }
    return out;
}

namespace {

const WallGraph::Position* find_position(const WallGraph& graph, int32_t id)
{
    for (const auto& p : graph.positions) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

// Whether the tile under (x, y) has any floor on a level.
bool floored(const LotArchitecture& arch, int level, float x, float y)
{
    const Array3D& pat = arch.floor_patterns;
    if (x < 0 || y < 0 || level < 0 || level >= pat.depth) return false;
    const int tx = static_cast<int>(x), ty = static_cast<int>(y);
    if (tx >= pat.width || ty >= pat.height) return false;
    for (int k = 0; k < 4; ++k) {
        if (pat.u16(level, tx, ty, k) != 0) return true;
    }
    return false;
}

} // namespace

int wall_line_level(const LotArchitecture& arch, size_t line)
{
    if (line >= arch.wall_graph.lines.size()) return -1;
    const WallGraph::Position* from = find_position(arch.wall_graph, arch.wall_graph.lines[line].from);
    return from ? from->level - arch.base_floor : -1;
}

int32_t wall_line_type(const LotArchitecture& arch, size_t line)
{
    if (line >= arch.wall_graph.lines.size()) return WallLayer::ThinFence;
    auto it = arch.wall_layer.walls.find(arch.wall_graph.lines[line].layer);
    return it == arch.wall_layer.walls.end() ? WallLayer::ThinFence : it->second.type;
}

bool is_lowerable_wall(const LotArchitecture& arch, size_t line) { return wall_line_type(arch, line) == WallLayer::Normal; }

bool is_half_wall(const LotArchitecture& arch, size_t line)
{
    if (line >= arch.wall_graph.lines.size()) return false;
    auto it = arch.wall_layer.walls.find(arch.wall_graph.lines[line].layer);
    if (it == arch.wall_layer.walls.end()) return false;
    const WallLayer::Entry& e = it->second;
    return is_fence(e.type) && (e.pattern1 != 0xFFFF || e.pattern2 != 0xFFFF);
}

int top_built_level(const LotArchitecture& arch)
{
    int top = std::max(0, -arch.base_floor);
    const Array3D& pat = arch.floor_patterns;
    for (int level = pat.depth - 1; level > top; --level) {
        bool any = false;
        for (int x = 0; x < pat.width && !any; ++x) {
            for (int y = 0; y < pat.height && !any; ++y) any = floored(arch, level, x + 0.5f, y + 0.5f);
        }
        if (any) {
            top = level;
            break;
        }
    }
    for (size_t i = 0; i < arch.wall_graph.lines.size(); ++i) {
        if (wall_line_type(arch, i) == WallLayer::Roof) continue;
        top = std::max(top, wall_line_level(arch, i));
    }
    return top;
}

WallLineRooms wall_line_rooms(const LotArchitecture& arch)
{
    const WallGraph& graph = arch.wall_graph;
    WallLineRooms out;
    out.sides.assign(graph.lines.size(), {0, 0});
    struct Sides {
        bool ok = false;
        float lx = 0, ly = 0, rx = 0, ry = 0; // points just off the wall's middle, left and right
        int level = 0;
    };
    std::vector<Sides> sides(graph.lines.size());
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        if (!is_lowerable_wall(arch, i)) continue;
        const WallGraph::Position* a = find_position(graph, graph.lines[i].from);
        const WallGraph::Position* b = find_position(graph, graph.lines[i].to);
        if (!a || !b) continue;
        float dx = b->x - a->x, dy = b->y - a->y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0) continue;
        dx /= len, dy /= len;
        const float mx = (a->x + b->x) / 2, my = (a->y + b->y) / 2;
        // Left is (dy, -dx), as in build_walls.
        sides[i] = {true, mx + dy * 0.5f, my - dx * 0.5f, mx - dy * 0.5f, my + dx * 0.5f, a->level - arch.base_floor};
    }

    // Rooms: 0 is outdoors. Which of a line's two rooms lies on its left is
    // learned from the lot itself, from walls between a room and outdoors
    // where only the room side has a floor. Without enough of those, a side
    // with a floor counts as indoors.
    int left_first = 0, right_first = 0;
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const Sides& s = sides[i];
        const WallGraph::Line& line = graph.lines[i];
        if (!s.ok || (line.room1 == 0) == (line.room2 == 0)) continue;
        const bool left_floor = floored(arch, s.level, s.lx, s.ly), right_floor = floored(arch, s.level, s.rx, s.ry);
        if (left_floor == right_floor) continue;
        const bool room1_indoors_side_left = left_floor == (line.room1 != 0);
        (room1_indoors_side_left ? left_first : right_first) += 1;
    }
    // Lots changed in Build mode have their rooms worked out (room1 on the
    // left) even where nothing tells which side is which yet (no floors).
    bool any_rooms = false;
    for (const auto& line : graph.lines) any_rooms = any_rooms || line.room1 != 0 || line.room2 != 0;
    const bool rooms_known = (std::max(left_first, right_first) >= 3 && std::max(left_first, right_first) > 2 * std::min(left_first, right_first)) ||
        (any_rooms && left_first + right_first == 0);
    const bool room1_left = left_first >= right_first;
    out.known = rooms_known;
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const Sides& s = sides[i];
        if (!s.ok) continue;
        const WallGraph::Line& line = graph.lines[i];
        if (rooms_known) {
            out.sides[i] = {room1_left ? line.room1 : line.room2, room1_left ? line.room2 : line.room1};
        } else {
            // Unknown rooms: a floored side stands for "a room" (-1).
            out.sides[i] = {floored(arch, s.level, s.lx, s.ly) ? -1 : 0, floored(arch, s.level, s.rx, s.ry) ? -1 : 0};
        }
    }
    return out;
}

std::vector<uint8_t> indoor_sides(const LotArchitecture& arch)
{
    const WallLineRooms rooms = wall_line_rooms(arch);
    std::vector<uint8_t> out(rooms.sides.size(), 0);
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<uint8_t>((rooms.sides[i].first != 0 ? 1 : 0) | (rooms.sides[i].second != 0 ? 2 : 0));
    }
    return out;
}

bool is_exterior_wall(const std::vector<uint8_t>& sides, size_t line)
{
    return line < sides.size() && (sides[line] == 1 || sides[line] == 2);
}

std::vector<bool> cutaway_walls(const LotArchitecture& arch, float toward_x, float toward_y)
{
    const WallGraph& graph = arch.wall_graph;
    std::vector<bool> out(graph.lines.size(), false);
    if (const float l = std::sqrt(toward_x * toward_x + toward_y * toward_y); l > 0) toward_x /= l, toward_y /= l;
    const WallLineRooms rooms = wall_line_rooms(arch);
    const std::vector<uint8_t> indoors = indoor_sides(arch);

    struct Segment {
        float ax, ay, bx, by;
        int level;
    };
    std::vector<Segment> segments(graph.lines.size(), Segment{0, 0, 0, 0, -1});
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        if (!is_lowerable_wall(arch, i)) continue;
        const WallGraph::Position* a = find_position(graph, graph.lines[i].from);
        const WallGraph::Position* b = find_position(graph, graph.lines[i].to);
        if (a && b && (a->x != b->x || a->y != b->y)) segments[i] = {a->x, a->y, b->x, b->y, a->level};
    }
    // Whether, looking from the middle of line `i` along (dx, dy), another
    // wall of its floor stands in the way.
    auto wall_along = [&](size_t i, float dx, float dy) {
        const Segment& s = segments[i];
        const float ox = (s.ax + s.bx) / 2, oy = (s.ay + s.by) / 2;
        for (size_t k = 0; k < segments.size(); ++k) {
            const Segment& w = segments[k];
            if (k == i || w.level != s.level || w.level < 0) continue;
            // Solve o + d * r = w.a + (w.b - w.a) * u for r > 0, u in [0, 1].
            const float ex = w.bx - w.ax, ey = w.by - w.ay;
            const float det = ex * dy - ey * dx; // of [d, -e]
            if (std::abs(det) < 1e-6f) continue;
            const float px = w.ax - ox, py = w.ay - oy;
            const float r = (ex * py - ey * px) / det;
            const float u = (dx * py - dy * px) / det;
            if (r > 0.05f && u >= 0 && u <= 1) return true;
        }
        return false;
    };

    // With the lot's rooms known, as in the game: each enclosed room drops
    // the walls between the camera and its middle (those whose outside, away
    // from the room, turns toward the camera) and keeps its back walls up.
    // Walls that bound no room stay up.
    if (rooms.known) {
        struct Middle {
            double x = 0, y = 0, weight = 0;
        };
        std::unordered_map<int32_t, Middle> middles;
        for (size_t i = 0; i < graph.lines.size(); ++i) {
            const Segment& s = segments[i];
            if (s.level < 0) continue;
            const float len = std::hypot(s.bx - s.ax, s.by - s.ay);
            for (int32_t room : {rooms.sides[i].first, rooms.sides[i].second}) {
                if (room == 0) continue;
                Middle& m = middles[room];
                m.x += (s.ax + s.bx) / 2 * len, m.y += (s.ay + s.by) / 2 * len, m.weight += len;
            }
        }
        for (size_t i = 0; i < graph.lines.size(); ++i) {
            const Segment& s = segments[i];
            if (s.level < 0) continue;
            const float mx = (s.ax + s.bx) / 2, my = (s.ay + s.by) / 2;
            for (int32_t room : {rooms.sides[i].first, rooms.sides[i].second}) {
                if (room == 0) continue;
                const Middle& m = middles[room];
                if (m.weight <= 0) continue;
                // From the room's middle out to the wall: toward the camera?
                float ox = mx - static_cast<float>(m.x / m.weight), oy = my - static_cast<float>(m.y / m.weight);
                // Measured square to the wall, so a long wall's far end counts as its middle does.
                float nx = s.by - s.ay, ny = -(s.bx - s.ax);
                const float nl = std::hypot(nx, ny);
                nx /= nl, ny /= nl;
                if (nx * ox + ny * oy < 0) nx = -nx, ny = -ny;
                if (nx * toward_x + ny * toward_y > kCutawayRoomFacing) out[i] = true;
            }
        }
        return out;
    }

    // Rooms not known (a lot without room numbers): by floors and facing.
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const Segment& s = segments[i];
        if (s.level < 0) continue;
        float dx = s.bx - s.ax, dy = s.by - s.ay;
        const float len = std::sqrt(dx * dx + dy * dy);
        dx /= len, dy /= len;
        // Every inside wall (rooms on both sides, walled in on both sides) is
        // lowered, whichever way it runs.
        if (indoors[i] == 3 && wall_along(i, dy, -dx) && wall_along(i, -dy, dx)) {
            out[i] = true;
            continue;
        }
        // Other walls only when facing the camera fairly squarely; those seen
        // more nearly edge-on (turned over 60 degrees away) stay up.
        const float facing = dy * toward_x - dx * toward_y; // how squarely the left face (normal (dy, -dx)) looks at the camera
        if (std::abs(facing) < kCutawayFacing) continue;
        // There must be a room on the side away from the camera to see into,
        // and more of the house behind: looking on past the wall, another wall
        // of its floor stands in the way. The far walls of the house, with
        // only the yard (or an open porch) behind them, stay up.
        out[i] = (indoors[i] & (facing < 0 ? 1 : 2)) != 0 && wall_along(i, -toward_x, -toward_y);
    }
    return out;
}

std::vector<WallHeights> walls_down_heights(const LotArchitecture& arch)
{
    std::vector<WallHeights> out(arch.wall_graph.lines.size());
    for (size_t i = 0; i < out.size(); ++i) {
        if (is_lowerable_wall(arch, i) || is_half_wall(arch, i)) out[i] = {kWallStubHeight, kWallStubHeight};
    }
    return out;
}

std::vector<WallHeights> cutaway_heights(const LotArchitecture& arch, float toward_x, float toward_y)
{
    const WallGraph& graph = arch.wall_graph;
    const std::vector<bool> cut = cutaway_walls(arch, toward_x, toward_y);
    const std::vector<uint8_t> indoors = indoor_sides(arch);
    std::vector<WallHeights> out(graph.lines.size());
    std::unordered_map<int32_t, const WallGraph::Position*> positions;
    for (const auto& p : graph.positions) positions[p.id] = &p;
    std::unordered_map<int32_t, std::vector<size_t>> at_junction;
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        at_junction[graph.lines[i].from].push_back(i);
        at_junction[graph.lines[i].to].push_back(i);
    }
    // A line's direction leaving one of its ends, and its length.
    auto direction = [&](size_t line, int32_t from_junction, float& x, float& y) {
        const WallGraph::Line& l = graph.lines[line];
        auto a = positions.find(from_junction);
        auto b = positions.find(l.from == from_junction ? l.to : l.from);
        if (a == positions.end() || b == positions.end()) return 0.0f;
        x = b->second->x - a->second->x, y = b->second->y - a->second->y;
        const float len = std::sqrt(x * x + y * y);
        if (len > 0) x /= len, y /= len;
        return len;
    };
    const float tl = std::sqrt(toward_x * toward_x + toward_y * toward_y);
    const float ax = tl > 0 ? -toward_x / tl : 0, ay = tl > 0 ? -toward_y / tl : 0; // away from the camera

    // Where a run of lowered wall ends at a corner with an outside wall running
    // back (one that stays up), the lowered wall rises to meet it, as in the game:
    // full height at the corner, down to the stub kCutawayRamp along.
    constexpr float kFar = 1e9f;
    std::vector<float> from_d(graph.lines.size(), kFar), to_d(graph.lines.size(), kFar);
    struct Step {
        size_t line;
        int32_t junction;
        float distance;
    };
    std::vector<Step> todo;
    for (const auto& [j, members] : at_junction) {
        bool corner = false;
        for (size_t m : members) {
            float dx = 0, dy = 0;
            // Only an outside wall gets a wedge; where a cut wall meets an inside wall it stays down.
            if (!cut[m] && is_exterior_wall(indoors, m) && direction(m, j, dx, dy) > 0 && dx * ax + dy * ay > 0.3f) corner = true;
        }
        if (!corner) continue;
        for (size_t i : members) {
            if (!cut[i]) continue;
            // Only where the lowered run stops: not where it carries straight on through.
            float dx = 0, dy = 0;
            if (direction(i, j, dx, dy) <= 0) continue;
            bool through = false;
            for (size_t m : members) {
                float mx = 0, my = 0;
                if (m != i && cut[m] && direction(m, j, mx, my) > 0 && mx * dx + my * dy < -0.99f) through = true;
            }
            if (!through) todo.push_back({i, j, 0.0f});
        }
    }
    while (!todo.empty()) {
        const Step step = todo.back();
        todo.pop_back();
        const WallGraph::Line& l = graph.lines[step.line];
        float dx = 0, dy = 0;
        const float len = direction(step.line, step.junction, dx, dy);
        float& near = l.from == step.junction ? from_d[step.line] : to_d[step.line];
        float& far = l.from == step.junction ? to_d[step.line] : from_d[step.line];
        if (step.distance >= near - 1e-4f) continue;
        near = step.distance;
        far = std::min(far, step.distance + len);
        if (step.distance + len >= kCutawayRamp) continue;
        // On along the same straight lowered wall.
        const int32_t next = l.from == step.junction ? l.to : l.from;
        for (size_t m : at_junction[next]) {
            if (m == step.line || !cut[m]) continue;
            float mx = 0, my = 0;
            if (direction(m, next, mx, my) <= 0 || mx * dx + my * dy < 0.99f) continue;
            todo.push_back({m, next, step.distance + len});
        }
    }
    auto ramp = [](float d) { return kWallHeight - (kWallHeight - kWallStubHeight) * std::min(d, kCutawayRamp) / kCutawayRamp; };
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        if (cut[i]) out[i] = {ramp(from_d[i]), ramp(to_d[i])};
    }
    return out;
}

int wall_line_through(const LotArchitecture& arch, float x, float y, float z, float& t, float tolerance)
{
    const WallGraph& graph = arch.wall_graph;
    const Array3D& elev = arch.elevation;
    const float p[2] = {x, y};
    int best = -1;
    float best_floor = 0;
    for (size_t i = 0; i < graph.lines.size(); ++i) {
        const WallGraph::Position* a = find_position(graph, graph.lines[i].from);
        const WallGraph::Position* b = find_position(graph, graph.lines[i].to);
        if (!a || !b) continue;
        float dx = b->x - a->x, dy = b->y - a->y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0) continue;
        dx /= len, dy /= len;
        const float along = (p[0] - a->x) * dx + (p[1] - a->y) * dy;
        const float across = (p[0] - a->x) * dy - (p[1] - a->y) * dx;
        if (std::abs(across) > tolerance || along < -1e-3f || along > len + 1e-3f) continue;
        const int level = a->level - arch.base_floor;
        if (level < 0 || level >= elev.depth || elev.width <= 0 || elev.height <= 0) continue;
        const int cx = std::clamp(static_cast<int>(a->x), 0, elev.width - 1), cy = std::clamp(static_cast<int>(a->y), 0, elev.height - 1);
        const float floor = elev.f32(level, cx, cy);
        if (z < floor - 0.1f || z > floor + kWallHeight - 0.05f) continue;
        // Of walls stacked on one line (a foundation under a house's walls,
        // one storey over another), the one on the highest floor under z.
        // On a tie, a whole wall wins over a foundation or deck side.
        const bool better = best < 0 || floor > best_floor + 0.01f ||
            (std::abs(floor - best_floor) <= 0.01f && is_lowerable_wall(arch, i) && !is_lowerable_wall(arch, static_cast<size_t>(best)));
        if (!better) continue;
        best = static_cast<int>(i);
        best_floor = floor;
        t = std::clamp(along / len, 0.0f, 1.0f);
    }
    return best;
}

int wall_line_of(const LotArchitecture& arch, const WallOpening& opening)
{
    float t = 0;
    return wall_line_through(arch, (opening.a[0] + opening.b[0]) / 2, (opening.a[1] + opening.b[1]) / 2, (opening.z0 + opening.z1) / 2, t);
}

std::unordered_map<uint32_t, std::string> load_catalog_materials(const ResourceIndex& index, size_t& failures)
{
    std::unordered_map<uint32_t, std::string> out;
    failures = 0;
    for (const ResourceKey& key : index.keys_of_type(type_ids::CatalogObject)) {
        std::string error;
        auto data = index.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        const auto guid = props ? props->get_u32("guid") : std::nullopt;
        if (!guid) {
            ++failures;
            continue;
        }
        if (const std::string* material = props->get("material"); material && !material->empty()) out[*guid] = *material;
    }
    return out;
}

} // namespace genie
