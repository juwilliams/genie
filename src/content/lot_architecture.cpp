#include "content/lot_architecture.h"

#include "content/binary_reader.h"
#include "content/property_set.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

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

std::vector<LotMesh> build_floors(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of)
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

std::vector<LotMesh> build_walls(const LotArchitecture& arch, const std::function<std::string(const std::string&)>& material_of)
{
    const WallGraph& graph = arch.wall_graph;
    const Array3D& elev = arch.elevation;
    std::vector<LotMesh> out;
    if (graph.lines.empty() || elev.depth == 0) return out;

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
        const WallLayer::Entry layer = layer_of(line);
        // Gable walls follow the roof above them, which isn't built yet.
        if (layer.type == WallLayer::Roof) continue;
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
        auto upper = [&](const V3& bottom, bool exact) {
            float h = top_level ? bottom.z + kWallHeight : (exact ? corner(level + 1, bottom.x, bottom.y) : interp(level + 1, bottom.x, bottom.y));
            if (half) h = std::min(h, bottom.z + 1.0f);
            return V3{bottom.x, bottom.y, h};
        };
        w[3] = upper(w[2], true);
        w[4] = upper(w[1], false);
        w[5] = upper(w[0], true);

        const float v_start = (w[5].z - w[0].z) / kWallHeight;
        const float v_mid = (w[4].z - w[1].z) / kWallHeight;
        const float v_end = (w[3].z - w[2].z) / kWallHeight;
        // Wallpaper is anchored to the top of a full wall and to the bottom of a half wall.
        float uv[6][2] = {
            {0, half ? 1 : v_start}, {0.5f, half ? 1 : v_mid}, {1, half ? 1 : v_end},
            {1, half ? 1 - v_end : 0}, {0.5f, half ? 1 - v_mid : 0}, {0, half ? 1 - v_start : 0},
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
            // The top of the wall, from face to face.
            const V3 top[8] = {w[5], w[4], w[3], r[3], r[4], r[5], center_start, center_end};
            float top_uv[8][2];
            for (int k = 0; k < 8; ++k) {
                top_uv[k][0] = 0;
                top_uv[k][1] = top[k].y;
            }
            add(mesh(kWallTopMaterial), top, top_uv, 8, V3{0, 0, 1}, {1, 0, 4, 5, 4, 0, 2, 1, 3, 4, 3, 1, 7, 2, 3, 6, 5, 0});
        }

        if (left) add(mesh(*left), w, uv, 6, left_n, {0, 5, 4, 4, 1, 0, 1, 4, 3, 3, 2, 1});
        if (right) {
            float ruv[6][2];
            std::memcpy(ruv, uv, sizeof(uv));
            ruv[0][0] = 1;
            ruv[2][0] = 0;
            ruv[3][0] = 0;
            ruv[5][0] = 1;
            add(mesh(*right), r, ruv, 6, right_n, {0, 1, 4, 4, 5, 0, 1, 2, 3, 3, 4, 1});
        }

        // Close off the ends of walls that stop on their own.
        if (thick) {
            const float cap_u = 1 - kWallThickness * 2;
            if (right && junctions[line.to].size() == 1) {
                const float bottom_v = (w[3].z - w[2].z) / kWallHeight;
                const V3 end[4] = {w[2], r[2], r[3], w[3]};
                const float end_uv[4][2] = {{cap_u, bottom_v}, {1, bottom_v}, {1, 0}, {cap_u, 0}};
                add(mesh(*right), end, end_uv, 4, dir, {0, 3, 2, 2, 1, 0});
            }
            if (left && junctions[line.from].size() == 1) {
                const float bottom_v = (w[5].z - w[0].z) / kWallHeight;
                const V3 end[4] = {r[0], w[0], w[5], r[5]};
                const float end_uv[4][2] = {{cap_u, bottom_v}, {1, bottom_v}, {1, 0}, {cap_u, 0}};
                add(mesh(*left), end, end_uv, 4, dir * -1, {0, 3, 2, 2, 1, 0});
            }
        }
    }
    return out;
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
