#include "test_framework.h"

#include "content/hash.h"
#include "content/lot.h"
#include "content/lot_architecture.h"
#include "content/lot_roof.h"
#include "content/lot_object.h"
#include "content/neighborhood_decorations.h"
#include "content/property_set.h"
#include "content/scenegraph.h"
#include "content/sim.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

using namespace genie;

namespace {

struct Writer {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(v & 0xFF); u8(v >> 8); }
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) u8((v >> (8 * i)) & 0xFF); }
    void f32(float f) { uint32_t u; std::memcpy(&u, &f, 4); u32(u); }
    void str(const std::string& s) { u8(static_cast<uint8_t>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
    void str32(const std::string& s) { u32(static_cast<uint32_t>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
    void type(const std::string& name, uint32_t id, uint32_t version) { str(name); u32(id); u32(version); }
    void resource(const std::string& name) { type("cSGResource", 0, 2); str(name); }
};

void rcol_header(Writer& w, std::vector<uint32_t> types)
{
    w.u32(0xFFFF0001);
    w.u32(0); // links
    w.u32(static_cast<uint32_t>(types.size()));
    for (uint32_t t : types) w.u32(t);
}

} // namespace

TEST_CASE("property sets parse from XML and CPF")
{
    const std::string xml = "<?xml version=\"1.0\"?>\n<cGZPropertySetString>\n"
                            "  <AnyUint32 key=\"guid\" type=\"0xeb61e4f7\">0x1A2B</AnyUint32>\n"
                            "  <AnyString key=\"modelname\" type=\"0x0b8bea18\">tree&amp;co</AnyString>\n"
                            "  <AnyUint32 key=\"cost\" type=\"0xeb61e4f7\">25</AnyUint32>\n"
                            "</cGZPropertySetString>\n";
    std::string error;
    auto set = PropertySet::parse({reinterpret_cast<const uint8_t*>(xml.data()), xml.size()}, error);
    CHECK(set.has_value());
    CHECK(set && set->get_u32("guid") == 0x1A2Bu);
    CHECK(set && set->get_u32("COST") == 25u);
    CHECK(set && set->get("modelname") && *set->get("modelname") == "tree&co");

    Writer w;
    w.u32(0xCBE750E0);
    w.u16(2);
    w.u32(2);
    w.u32(0xEB61E4F7);
    w.str32("guid");
    w.u32(77);
    w.u32(0x0B8BEA18);
    w.str32("modelname");
    w.str32("bush");
    auto cpf = PropertySet::parse(w.b, error);
    CHECK(cpf && cpf->get_u32("guid") == 77u && *cpf->get("modelname") == "bush");
}

TEST_CASE("neighborhood decorations parse all four sections")
{
    Writer w;
    auto position = [&](float x, float y, float z) {
        w.u8(2);
        w.f32(x);
        w.f32(y);
        w.f32(z);
        for (int i = 0; i < 4; ++i) w.f32(0);
    };
    auto road = [&](uint32_t piece, uint8_t connections) {
        position(5, 6, 7);
        w.u8(3);
        for (int c = 0; c < 4; ++c) {
            w.f32(static_cast<float>(c));
            w.f32(1);
            w.f32(2);
            w.f32(0);
            w.f32(0);
        }
        w.u32(piece);
        w.u32(0);
        w.u8(0);
        w.u8(connections);
        w.u32(1); // one addon
        w.u32(9);
        for (int i = 0; i < 5; ++i) w.f32(0);
    };
    w.u32(111);
    w.u16(8);
    w.u32(1);
    position(100, 200, 300);
    w.u8(8);
    w.f32(90);
    w.u32(0xABCD);
    w.u16(3);
    w.u32(1);
    road(0x4B00, 10);
    w.u16(3);
    w.u32(1);
    road(0x00120000, 5);
    w.u8(1); // old version: offsets scaled by 1.25
    w.f32(4);
    w.f32(8);
    w.f32(1);
    for (float q : {0.0f, 0.0f, 0.0f, 1.0f}) w.f32(q);
    for (int i = 0; i < 3; ++i) w.f32(0);
    w.u16(8);
    w.u32(1);
    position(1, 2, 3);
    w.u8(8);
    w.u32(0x55);
    w.f32(180);

    std::string error;
    auto d = NeighborhoodDecorations::parse(w.b, error);
    CHECK(d.has_value());
    if (!d) return;
    CHECK(d->flora.size() == 1 && d->flora[0].guid == 0xABCDu && d->flora[0].rotation_deg == 90.0f);
    CHECK(d->flora[0].position.x == 100.0f && d->flora[0].position.z == 300.0f);
    CHECK(d->roads.size() == 1 && d->roads[0].connections == 10 && d->roads[0].corners[3][0] == 3.0f);
    CHECK(d->roads[0].texture_name("new_roads_", "_txtr") == "new_roads_00004b04_txtr");
    CHECK(d->bridges.size() == 1 && d->bridges[0].offset[0] == 5.0f && d->bridges[0].offset[1] == 10.0f);
    CHECK(d->bridges[0].model_name() == "0012-bridge_cres");
    CHECK(d->props.size() == 1 && d->props[0].guid == 0x55u && d->props[0].rotation_deg == 180.0f);

    // Truncated data is rejected rather than read past the end.
    std::vector<uint8_t> cut(w.b.begin(), w.b.begin() + 40);
    CHECK(!NeighborhoodDecorations::parse(cut, error).has_value());
}

TEST_CASE("scenegraph collections parse materials, shapes and geometry")
{
    Writer w;
    rcol_header(w, {sg::block::Material, sg::block::Shape, sg::block::GeometryData});

    // cMaterialDefinition
    const size_t material_start = w.b.size();
    w.type("cMaterialDefinition", sg::block::Material, 11);
    w.resource("mat_txmt");
    w.str("mat");
    w.str("StandardMaterial");
    w.u32(2);
    w.str("stdMatBaseTextureName");
    w.str("bark");
    w.str("stdMatAlphaTestEnabled");
    w.str("1");
    w.u32(1);
    w.str("bark");
    const size_t material_end = w.b.size();

    // cShape (version 8: lod list, inline mesh names)
    w.type("cShape", sg::block::Shape, 8);
    w.resource("tree_shpe");
    w.type("cReferentNode", 0, 1);
    w.type("cObjectGraphNode", 0, 4);
    w.u32(0); // extensions
    w.str("");
    w.u32(1);
    w.u32(0);  // lods
    w.u32(1);  // meshes
    w.u32(0);  // lod
    w.u8(1);   // inline name
    w.str("tree_tslocator_gmnd");
    w.u32(1);  // material binds
    w.str("trunk");
    w.str("mat");
    w.u8(1);
    w.u32(0);
    w.u32(0);

    // cGeometryDataContainer (version 4): position + uv elements, one primitive.
    w.type("cGeometryDataContainer", sg::block::GeometryData, 4);
    w.resource("tree_gmdc");
    w.u32(2); // elements
    const float pos[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    w.u32(3);
    w.u32(0x5B830781);
    w.u32(1);
    w.u32(2);
    w.u32(0);
    w.u32(sizeof(pos));
    for (float f : pos) w.f32(f);
    w.u32(0); // element index list
    const float uv[] = {0, 0, 1, 0, 0, 1};
    w.u32(3);
    w.u32(0xBB8307AB);
    w.u32(1);
    w.u32(1);
    w.u32(0);
    w.u32(sizeof(uv));
    for (float f : uv) w.f32(f);
    w.u32(0);
    w.u32(1); // components
    w.u32(2);
    w.u16(0);
    w.u16(1);
    w.u32(3);
    w.u32(2);
    w.u32(0); // vertex aliases
    w.u32(0); // normal aliases
    w.u32(0); // uv aliases
    w.u32(1); // primitives
    w.u32(2);
    w.u32(0);
    w.str("trunk");
    w.u32(3);
    w.u16(0);
    w.u16(1);
    w.u16(2);
    w.u32(0);
    w.u32(0); // bone remap
    w.u32(0); // bind poses
    w.u32(0); // morph targets
    w.u32(0); // static bounds (no vertices)
    w.u32(0); // bones

    std::string error;
    auto c = sg::Collection::parse(w.b, error);
    CHECK(c.has_value());
    const size_t material_bytes = material_end - material_start;
    if (!c) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return;
    }
    CHECK(c->complete && c->blocks.size() == 3);
    const sg::Block* mat = c->first(sg::block::Material);
    CHECK(mat && mat->material_type == "StandardMaterial" && mat->property("stdMatBaseTextureName") && *mat->property("stdMatBaseTextureName") == "bark");
    const sg::Block* shape = c->first(sg::block::Shape);
    CHECK(shape && shape->meshes.size() == 1 && shape->bindings.size() == 1 && shape->bindings[0].first == "trunk");
    const sg::Block* geo = c->first(sg::block::GeometryData);
    CHECK(geo && geo->primitives.size() == 1);
    if (geo && !geo->primitives.empty()) {
        const sg::Primitive& p = geo->primitives[0];
        CHECK(p.name == "trunk" && p.positions.size() == 9 && p.uvs.size() == 6 && p.normals.empty() && p.indices.size() == 3);
        CHECK(p.positions[3] == 1.0f && p.uvs[5] == 1.0f);
    }

    // An unsupported block keeps everything parsed before it.
    Writer partial;
    rcol_header(partial, {sg::block::Material, 0x12345678});
    partial.b.insert(partial.b.end(), w.b.begin() + static_cast<std::ptrdiff_t>(material_start),
        w.b.begin() + static_cast<std::ptrdiff_t>(material_start + material_bytes));
    partial.type("cMystery", 0x12345678, 1);
    auto pc = sg::Collection::parse(partial.b, error);
    CHECK(pc && !pc->complete && pc->blocks.size() == 1 && pc->blocks[0].type == sg::block::Material);
    CHECK(sg::strip_name_prefix("##0x1c050000!foo_txtr") == "foo_txtr");
}

TEST_CASE("lot info gives the lot's size, position and facing")
{
    Writer w;
    w.u16(13);  // lot info version
    w.u16(6);   // base lot info version
    w.u32(4);   // width
    w.u32(3);   // depth
    w.u8(0);    // type
    w.u8(0x5);  // roads along edges
    w.u8(2);    // creation front edge
    w.u32(0);   // flags
    w.str32("A Lot");
    w.str32("");
    w.u32(2);   // height samples
    w.f32(1);
    w.f32(2);
    w.u32(67);  // location x
    w.u32(56);  // location y
    w.f32(324.25f);
    w.u32(11);  // lot id
    w.u8(1);    // current front edge

    std::string error;
    auto lot = LotInfo::parse(w.b, error);
    CHECK(lot.has_value());
    if (!lot) return;
    CHECK(lot->width == 4 && lot->depth == 3 && lot->creation_front_edge == 2 && lot->front_edge == 1);
    CHECK(lot->location_x == 67 && lot->location_y == 56 && lot->height == 324.25f && lot->lot_id == 11);

    std::vector<uint8_t> cut(w.b.begin(), w.b.end() - 6);
    CHECK(!LotInfo::parse(cut, error).has_value());
}

TEST_CASE("lot objects give their model and placement, including wrapped ones")
{
    auto var = [](Writer& w, const std::string& s) { w.str(s); };
    Writer w;
    for (int i = 0; i < 64; ++i) w.u8(0);
    w.u32(1);
    w.u32(10);
    var(w, "cAnimatable"); // animated objects wrap a plain cObject
    w.u32(2);
    w.u32(17);
    var(w, "cObject");
    var(w, "chair_fancy");
    w.u32(1);           // skins
    var(w, "skin");
    w.u32(0);           // skin type (version > 16)
    w.u32(1);           // overrides
    var(w, "mat");
    var(w, "subset");
    for (float f : {1.5f, 2.5f, 0.25f}) w.f32(f);
    for (float f : {0.0f, 0.0f, 0.7071f, 0.7071f}) w.f32(f);
    w.u32(3); // its model's nodes, as they were posed
    for (const char* node : {"Chair_objt", "root_trans", "root_rot"}) {
        var(w, node);
        for (float f : {0.0f, 0.0f, 0.03f, 0.0f, 0.0f, 0.0f, 1.0f}) w.f32(f);
    }

    std::string error;
    auto obj = LotObject::parse(w.b, error);
    CHECK(obj.has_value());
    if (!obj) return;
    CHECK(obj->kind == "cAnimatable" && obj->resource == "chair_fancy");
    CHECK(obj->position[0] == 1.5f && obj->position[2] == 0.25f && obj->rotation[3] == 0.7071f);
    CHECK(obj->roots.size() == 2 && obj->roots[0].name == "root_trans" && obj->roots[0].position[2] == 0.03f);
    CHECK(obj->materials.size() == 1);
    CHECK(obj->materials[0].first == "subset" && obj->materials[0].second == "mat");

    std::vector<uint8_t> cut(w.b.begin(), w.b.begin() + 90);
    CHECK(!LotObject::parse(cut, error).has_value());
}

namespace {

void lot_block(Writer& w, uint32_t id, const std::string& name)
{
    for (int i = 0; i < 64; ++i) w.u8(0);
    w.u32(id);
    w.u32(1);
    w.str(name);
}

} // namespace

TEST_CASE("lot string maps and 3D arrays parse")
{
    Writer m;
    lot_block(m, type_ids::LotStringMap, "cStringMap");
    m.u32(2);
    m.str("carpet");
    m.u16(1);
    m.u32(0);
    m.str("0cc14456");
    m.u16(4);
    m.u32(0);
    std::string error;
    auto map = StringMap::parse(m.b, error);
    CHECK(map.has_value());
    CHECK(map && map->entries.size() == 2 && map->find(4) && *map->find(4) == "0cc14456" && !map->find(2));

    // 2x3 cells, 2 levels, floats; cell = x * height + y within a level.
    Writer a;
    lot_block(a, type_ids::Lot3DArray, "c3DArray");
    a.u32(2);
    a.u32(3);
    a.u32(2);
    for (int i = 0; i < 12; ++i) a.f32(static_cast<float>(i));
    auto arr = Array3D::parse(a.b, error);
    CHECK(arr.has_value());
    CHECK(arr && arr->element_size == 4 && arr->f32(0, 1, 2) == 5.0f && arr->f32(1, 0, 1) == 7.0f);
    CHECK(arr && arr->cell(2, 0, 0) == nullptr && arr->cell(0, 2, 0) == nullptr);

    Writer bad;
    lot_block(bad, type_ids::Lot3DArray, "cStringMap");
    CHECK(!Array3D::parse(bad.b, error).has_value());
}

TEST_CASE("floor materials come from the catalog or the covering's name")
{
    const std::string carpet = "floor_carpet_blue";
    auto catalog = [&](uint32_t guid) -> const std::string* { return guid == 0x0CC14456 ? &carpet : nullptr; };
    CHECK(floor_material_name("cc14456", catalog) == "floor_carpet_blue");
    CHECK(floor_material_name("0cc14456", catalog) == "floor_carpet_blue");
    CHECK(floor_material_name("12345678", catalog) == kFloorFallbackMaterial);
    CHECK(floor_material_name("tile_white", catalog) == "floor_tile_white");
    CHECK(floor_material_name("floor_tile_white", catalog) == "floor_tile_white");
}

TEST_CASE("floors are built per triangle with edges above the ground")
{
    LotArchitecture arch;
    arch.floor_map.entries = {{1, "a"}, {2, "b"}};
    arch.base_floor = 0;
    // 2x1 tiles, 2 levels; elevation is 3x2 corners per level.
    arch.floor_patterns = Array3D{2, 1, 2, 8, std::vector<uint8_t>(2 * 1 * 2 * 8, 0)};
    arch.elevation = Array3D{3, 2, 2, 4, std::vector<uint8_t>(3 * 2 * 2 * 4, 0)};
    auto set_pattern = [&](int level, int x, uint16_t px, uint16_t py, uint16_t pz, uint16_t pw) {
        uint8_t* p = arch.floor_patterns.data.data() + (static_cast<size_t>(level) * 2 + x) * 8;
        const uint16_t v[4] = {px, py, pz, pw};
        std::memcpy(p, v, 8);
    };
    for (int i = 0; i < 6; ++i) {
        const float h = 3.0f;
        std::memcpy(arch.elevation.data.data() + (6 + i) * 4, &h, 4);
    }
    set_pattern(0, 0, 1, 1, 1, 1);     // ground: one full tile of "a"
    set_pattern(1, 0, 1, 1, 2, 2);     // upstairs: a tile split between "a" and "b"
    set_pattern(1, 1, 0, 0, 0, 0);

    auto floors = build_floors(arch, [](const std::string& v) { return "floor_" + v; });
    size_t a = 0, b = 0, edge = 0;
    float top = -1;
    for (const auto& g : floors) {
        const size_t tris = g.indices.size() / 3;
        if (g.material == "floor_a") a = tris;
        if (g.material == "floor_b") b = tris;
        if (g.material == kFloorEdgeMaterial) edge = tris;
        if (g.material == "floor_b") top = g.vertices[2];
    }
    CHECK(a == 4 + 2 && b == 2);
    CHECK(top == 3.0f);
    // The upstairs tile shows its thickness only toward the empty tile beside
    // it (one quad); the lot's border needs none.
    CHECK(edge == 2);
}

TEST_CASE("wall layers parse and wall coverings name their materials")
{
    Writer w;
    lot_block(w, type_ids::LotWallLayer, "cWallLayer");
    w.u32(2);
    w.u32(7);
    w.u32(WallLayer::Normal);
    w.u16(1);
    w.u16(0xFFFF);
    w.u32(9);
    w.u32(16);
    w.u16(3);
    w.u16(4);
    std::string error;
    auto layer = WallLayer::parse(w.b, error);
    CHECK(layer.has_value());
    CHECK(layer && layer->walls.size() == 2 && layer->walls.at(7).pattern2 == 0xFFFF && layer->walls.at(9).type == WallLayer::Deck);

    const std::string paper = "wall_stripes_base";
    auto catalog = [&](uint32_t guid) -> const std::string* { return guid == 0xABCDEF01 ? &paper : nullptr; };
    CHECK(wall_material_name("abcdef01", catalog) == "wall_stripes_base");
    CHECK(wall_material_name("00000001", catalog) == kWallFallbackMaterial);
    CHECK(wall_material_name("blank", catalog) == kWallFallbackMaterial);
    CHECK(wall_material_name("deckskirtminimal", catalog).empty());
    CHECK(wall_material_name("paint_white", catalog) == "wall_paint_white_base");
    CHECK(wall_material_name("wall_paint_white", catalog) == "wall_paint_white_base");
}

TEST_CASE("walls meeting at a corner close it, and free ends are capped")
{
    LotArchitecture arch;
    arch.floor_patterns = Array3D{2, 2, 1, 8, std::vector<uint8_t>(2 * 2 * 8, 0)};
    arch.elevation = Array3D{3, 3, 1, 4, std::vector<uint8_t>(3 * 3 * 4, 0)};
    arch.wall_map.entries = {{1, "a"}, {2, "b"}};
    arch.wall_layer.walls[7] = WallLayer::Entry{7, WallLayer::Normal, 1, 2};
    arch.wall_graph.positions = {{1, 0, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 0}};
    arch.wall_graph.lines = {{7, 1, 0, 2, 0}, {7, 2, 0, 3, 0}};

    auto walls = build_walls(arch, [](const std::string& v) { return v; });
    size_t a = 0, b = 0, top = 0, corner_hits = 0;
    float highest = 0;
    for (const auto& g : walls) {
        const size_t tris = g.indices.size() / 3;
        if (g.material == "a") a = tris;
        if (g.material == "b") b = tris;
        if (g.material == kWallTopMaterial) top = tris;
        for (size_t v = 0; v + 8 <= g.vertices.size(); v += 8) {
            highest = std::max(highest, g.vertices[v + 2]);
            if (g.material == "a" && std::abs(g.vertices[v] - 1.075f) < 1e-4f && std::abs(g.vertices[v + 1] + 0.075f) < 1e-4f) ++corner_hits;
        }
    }
    // Two wall faces per side (4 triangles each), plus the side's half of
    // each of the two free ends (2 triangles each): an end is covered on
    // each side of the wall's line as that side's face is.
    CHECK(a == 12 && b == 12);
    CHECK(top == 12);
    CHECK(highest == kWallHeight);
    // Both walls' outer faces reach the same outside corner (bottom and top vertices).
    CHECK(corner_hits == 4);
}

TEST_CASE("roofs parse, give heights for gable walls, and build shingles")
{
    Writer w;
    for (int i = 0; i < 64; ++i) w.u8(0);
    w.u32(type_ids::LotRoof);
    w.u32(1); // version 1: no angle or style
    w.u32(1);
    w.u32(5);
    w.f32(0);
    w.f32(0);
    w.u32(0);
    w.f32(4);
    w.f32(4);
    w.u32(0);
    w.u32(RoofEntry::Hip);
    w.u32(0x1234);
    std::string error;
    auto entries = RoofEntry::parse_all(w.b, error);
    CHECK(entries.has_value());
    if (!entries) return;
    CHECK(entries->size() == 1 && (*entries)[0].x_to == 4.0f && (*entries)[0].type == RoofEntry::Hip && (*entries)[0].angle == 0.5f);

    const Array3D flat{5, 5, 1, 4, std::vector<uint8_t>(5 * 5 * 4, 0)};
    const RoofCollection hip(*entries, flat, 0);
    CHECK(hip.size() == 1 && hip.style() == 0x1234u);
    // Rises one unit per tile from each eave to the peak in the middle.
    CHECK(std::abs(hip.height_at(2, 2, 0, -1) - 2.0f) < 1e-4f);
    CHECK(std::abs(hip.height_at(0.25f, 2, 0, -1) - 0.25f) < 1e-4f);
    CHECK(hip.height_at(9, 9, 0, -1) == -1.0f);
    CHECK(hip.height_at(2, 2, 1, -1) == -1.0f);

    LotMesh top, edges, trim, under;
    hip.build(top, edges, trim, under);
    CHECK(!top.indices.empty() && !under.indices.empty() && !trim.indices.empty());
    float lo = 1e9f, hi = -1e9f;
    for (size_t v = 0; v + 8 <= top.vertices.size(); v += 8) {
        lo = std::min(lo, top.vertices[v + 2]);
        hi = std::max(hi, top.vertices[v + 2]);
    }
    CHECK(hi <= 2.0f + 0.075f + 1e-3f && lo < 0.0f); // eaves hang below the walls' tops

    // A long gable over the same square: the walls at its ends become gables.
    LotArchitecture arch;
    arch.floor_patterns = Array3D{4, 4, 1, 8, std::vector<uint8_t>(4 * 4 * 8, 0)};
    arch.elevation = flat;
    arch.roofs = *entries;
    arch.roofs[0].type = RoofEntry::LongGable;
    arch.wall_map.entries = {{1, "a"}};
    arch.wall_layer.walls[3] = WallLayer::Entry{3, WallLayer::Roof, 1, 1};
    arch.wall_graph.positions = {{1, 0, 0, 0}, {2, 0, 4, 0}};
    arch.wall_graph.lines = {{3, 1, 0, 2, 0}};
    float peak = 0;
    for (const auto& g : build_walls(arch, [](const std::string& v) { return v; })) {
        for (size_t v = 0; v + 8 <= g.vertices.size(); v += 8) peak = std::max(peak, g.vertices[v + 2]);
    }
    CHECK(std::abs(peak - (2.0f - 0.1875f)) < 1e-3f);
}

TEST_CASE("a person's Sim is found by the GUID in its record")
{
    const std::unordered_map<uint32_t, std::filesystem::path> by_guid = {{0x8A61C3E5u, "N001_User00007.package"}};
    std::vector<uint8_t> record(64, 0);
    // A record also names other Sims' files; only the GUID counts. Unaligned on purpose.
    const char* text = "N001_User00002";
    std::memcpy(record.data() + 3, text, std::strlen(text));
    const uint32_t guid = 0x8A61C3E5u;
    std::memcpy(record.data() + 41, &guid, 4);
    CHECK(genie::person_character_file(record, by_guid) == std::filesystem::path("N001_User00007.package"));
    std::vector<uint8_t> other(64, 0);
    std::memcpy(other.data() + 3, text, std::strlen(text));
    CHECK(genie::person_character_file(other, by_guid).empty());
}

TEST_CASE("Sim posing turns about a point")
{
    // A quarter turn about +Y through (0, 0, 1): (1, 0, 1) goes to (0, 0, 0).
    const float axis[3] = {0, 1, 0}, about[3] = {0, 0, 1}, p[3] = {1, 0, 1};
    const genie::SimTransform r = genie::SimTransform::rotation(axis, 3.14159265f / 2, about);
    float out[3];
    r.point(p, out);
    CHECK(std::abs(out[0]) < 1e-5f && std::abs(out[1]) < 1e-5f && std::abs(out[2]) < 1e-5f);
    // Composition applies the right-hand transform first.
    genie::sg::Transform t;
    t.t[0] = 2;
    const genie::SimTransform moved = r * genie::SimTransform::from(t); // move +2 x, then turn
    const float origin[3] = {-1, 0, 1};
    moved.point(origin, out);
    CHECK(std::abs(out[0]) < 1e-5f && std::abs(out[2]) < 1e-5f);
}

TEST_CASE("Sim animation turns bones and skins vertices with them")
{
    genie::SimSkeleton skeleton;
    genie::SimSkeleton::Bone root;
    root.name = "root";
    root.bone_id = 0;
    genie::SimSkeleton::Bone arm;
    arm.name = "arm";
    arm.parent = 0;
    arm.bone_id = 1;
    arm.local.t[0] = 1;
    arm.world = genie::SimTransform::from(arm.local);
    skeleton.bones = {root, arm};

    // The root turns a quarter about Z: the arm's end moves from +X to +Y.
    genie::Animation animation;
    animation.duration_ticks = 100;
    genie::AnimationChannel turn;
    turn.name = "ROOT"; // names match without regard to case
    turn.attribute = genie::AnimationChannel::Rotation;
    turn.kind = genie::AnimationChannel::EulerDegrees;
    turn.components = {{{0, 0}}, {{0, 0}}, {{0, 0}, {100, 180}}};
    animation.channels.push_back(turn);

    const auto world = genie::pose_skeleton(skeleton, animation, 50); // halfway: 90 degrees
    float at[3];
    world[1].translation_column(at);
    CHECK(std::abs(at[0]) < 1e-4f);
    CHECK(std::abs(at[1] - 1) < 1e-4f);

    genie::SimRig::Mesh mesh;
    mesh.positions = {2, 0, 0};
    mesh.normals = {1, 0, 0};
    mesh.bones = {1, -1, -1, -1};
    mesh.weights = {1, 0, 0, 0};
    mesh.inverse_bind = {genie::SimTransform{}, skeleton.bones[1].world.inverse()};
    genie::ModelMesh out;
    out.vertices.assign(8, 0.0f);
    out.vertices[6] = 0.25f;
    genie::skin_sim_mesh(mesh, genie::joint_transforms(skeleton, world), out);
    CHECK(std::abs(out.vertices[0]) < 1e-4f);
    CHECK(std::abs(out.vertices[1] - 2) < 1e-4f);
    CHECK(std::abs(out.vertices[4] - 1) < 1e-4f); // the normal turns too
    CHECK(out.vertices[6] == 0.25f);              // uvs stay

    // Inverse undoes a transform.
    const genie::SimTransform both = world[1] * world[1].inverse();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) CHECK(std::abs(both.m[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-5f);
    }
}

#include "content/model.h"

namespace {
genie::AnimationChannel weight_channel(const std::string& name, float from, float to)
{
    genie::AnimationChannel c;
    c.name = name;
    c.attribute = genie::AnimationChannel::Weight;
    c.components = {{{0, from}, {100, to}}};
    return c;
}
} // namespace

TEST_CASE("blend shapes: a face moves by them, an object's stay as they were left")
{
    genie::Animation chew;
    chew.duration_ticks = 100;
    chew.channels.push_back(weight_channel("X_Mouth", 0, 1));

    genie::SimRig::Mesh face;
    face.positions = {2, 0, 0};
    face.normals = {1, 0, 0};
    face.bones = {0, -1, -1, -1};
    face.weights = {1, 0, 0, 0};
    face.inverse_bind = {genie::SimTransform{}};
    face.shapes = {{"l_brow", {0, 0, 9}}, {"x_mouth", {0, 4, 0}}};
    const auto weights = genie::shape_weights(face, chew, 50);
    CHECK(weights.size() == 2);
    CHECK(weights[0] == 0 && std::abs(weights[1] - 0.5f) < 1e-4f);
    genie::ModelMesh out;
    out.vertices.assign(8, 0.0f);
    genie::skin_sim_mesh(face, {genie::SimTransform{}}, out, weights);
    CHECK(std::abs(out.vertices[0] - 2) < 1e-4f);
    CHECK(std::abs(out.vertices[1] - 2) < 1e-4f);
    CHECK(out.vertices[2] == 0);

    // An object's: what the animation doesn't key is left as the last one
    // had it (a pastry eaten up stays so under a pose for its bones).
    genie::ModelMesh pastry;
    pastry.morphs = {{"half", {}}, {"none", {}}};
    genie::Animation none, reset;
    none.channels.push_back(weight_channel("none", 1, 1));
    const auto eaten = genie::object_morph_weights(pastry, none, 0);
    CHECK(eaten == (std::vector<float>{0, 1}));
    CHECK(genie::object_morph_weights(pastry, reset, 0, eaten) == eaten);
    CHECK(genie::object_morph_weights(pastry, reset, 0) == (std::vector<float>{0, 0}));
    // One that only weighs shapes is told from one that moves a node too:
    // it's laid over the milk being poured instead of ending it.
    CHECK(none.only_shapes());
    genie::Animation pour = none;
    pour.channels.emplace_back();
    pour.channels.back().attribute = genie::AnimationChannel::Position;
    CHECK(!pour.only_shapes());
    CHECK(!genie::Animation{}.only_shapes());
}

TEST_CASE("an animation held at a moment stays at it")
{
    genie::Animation breathe;
    breathe.duration_ticks = 100;
    breathe.channels.push_back(weight_channel("chest", 0, 10));
    const genie::Animation held = breathe.held_at(30);
    CHECK(held.duration_ticks == 100);
    CHECK(std::abs(held.channels[0].sample(0, 0) - 3) < 1e-4f);
    CHECK(std::abs(held.channels[0].sample(0, 90) - 3) < 1e-4f);
}

TEST_CASE("a child's animation moves the child, and an adult's pose can be laid over it")
{
    auto turn = [](const char* node) {
        genie::AnimationChannel c;
        c.name = node;
        c.target = 0;
        c.attribute = genie::AnimationChannel::Rotation;
        c.components = {{{0, 10}}, {{0, 0}}, {{0, 0}}};
        return c;
    };
    genie::Animation walk;
    walk.targets = {"cuSkel"};
    walk.channels = {turn("root_rot"), turn("l_upperarm")};
    CHECK(walk.sim_target(0));
    CHECK(walk.moves_sim_root());
    genie::Animation carry;
    carry.targets = {"auSkel"};
    carry.channels = {turn("r_upperarm")};
    CHECK(!carry.moves_sim_root());
    const genie::Animation both = walk.with(carry, true);
    CHECK(both.channels.size() == 3);
    CHECK(both.sim_target(both.channels.back().target));
    genie::Animation car;
    car.targets = {"vehicleTaxi"};
    car.channels = {turn("root_rot")};
    CHECK(!car.moves_sim_root());
}

TEST_CASE("a dance frees the hand the stance under it held")
{
    genie::Animation stance;
    stance.targets = {"cuSkel"};
    genie::Animation::IkChain hand;
    hand.begin = genie::crc32_mpeg2("l_upperarm"), hand.end = genie::crc32_mpeg2("l_hand");
    genie::Animation::IkChain other = hand;
    other.begin = genie::crc32_mpeg2("r_upperarm"), other.end = genie::crc32_mpeg2("r_hand");
    stance.ik_chains = {hand, other};
    auto turn = [](const char* node) {
        genie::AnimationChannel c;
        c.name = node;
        c.target = 0;
        c.attribute = genie::AnimationChannel::Rotation;
        c.components = {{{0, 10}}, {{0, 0}}, {{0, 0}}};
        return c;
    };
    genie::Animation dance;
    dance.targets = {"cuSkel"};
    dance.channels = {turn("root_rot"), turn("l_upperarm")};
    const genie::Animation both = stance.with(dance, true);
    CHECK(both.ik_chains.size() == 1);
    CHECK(both.ik_chains[0].end == other.end); // the arm it leaves alone
}

TEST_CASE("an arm turned joint by joint isn't held to where the pose under it reaches")
{
    auto turn = [](const char* node) {
        genie::AnimationChannel c;
        c.name = node;
        c.attribute = genie::AnimationChannel::Rotation;
        c.components = {{{0, 10}}, {{0, 0}}, {{0, 0}}};
        return c;
    };
    auto reach = [](const char* upper_arm, const char* hand) {
        genie::Animation::IkChain chain;
        chain.begin = genie::crc32_mpeg2(upper_arm);
        chain.end = genie::crc32_mpeg2(hand);
        return chain;
    };
    genie::Animation sit;
    sit.targets = {"auSkel"};
    sit.channels = {turn("root_rot"), turn("l_upperarm"), turn("r_upperarm")};
    sit.ik_chains = {reach("l_upperarm", "l_hand"), reach("r_upperarm", "r_hand")};
    genie::Animation eat; // the right arm only
    eat.targets = {"auSkel"};
    eat.channels = {turn("r_upperarm")};
    const genie::Animation both = eat.over(sit, 0);
    CHECK(both.ik_chains.size() == 1);
    CHECK(both.ik_chains[0].end == genie::crc32_mpeg2("l_hand"));
}

TEST_CASE("material types without a blend mode draw as their type says")
{
    auto make = [](const char* type, std::vector<std::pair<std::string, std::string>> props) {
        genie::sg::Block b;
        b.material_type = type;
        b.properties = std::move(props);
        return b;
    };
    using Blend = genie::ModelMaterial::Blend;
    // Ground shadows: texture alpha, unlit.
    auto shadow = genie::material_from_definition(make("TextureAlpha", {{"stdMatBaseTextureName", "s-alpha"}, {"stdMatDiffCoef", "0,0,0,1"}}), "s");
    CHECK(shadow.blend == Blend::Alpha && !shadow.lighting && shadow.texture == "s-alpha_txtr");
    // Vertex-alpha shadows blend even when told "none", and carry their alpha per vertex.
    auto fade = genie::material_from_definition(make("VertexAlpha", {{"stdMatAlphaBlendMode", "none"}, {"stdMatDiffCoef", "0,0,0,1"}}), "v");
    CHECK(fade.blend == Blend::Alpha && fade.vertex_alpha);
    auto grass = genie::material_from_definition(make("PhongTextureAlpha", {{"stdMatBaseTextureName", "g"}}), "g");
    CHECK(grass.blend == Blend::Alpha);
    auto patch = genie::material_from_definition(make("AdditiveTextureBlend", {{"stdMatBaseTextureName", "p"}}), "p");
    CHECK(patch.blend == Blend::Additive);
    // A plain material keeps its own blend mode.
    auto plain = genie::material_from_definition(make("StandardMaterial", {{"stdMatAlphaBlendMode", "none"}, {"stdMatBaseTextureName", "t"}}), "t");
    CHECK(plain.blend == Blend::None && !plain.vertex_alpha);
}

TEST_CASE("lot imposter materials draw as the game's imposters.matShad says")
{
    auto make = [](const char* type, std::vector<std::pair<std::string, std::string>> props) {
        genie::sg::Block b;
        b.material_type = type;
        b.properties = std::move(props);
        return b;
    };
    using Blend = genie::ModelMaterial::Blend;
    using Filter = genie::ModelMaterial::Filter;
    // Walls: point-sampled, kept above 64/255 alpha, blended pre-multiplied with depth writes.
    auto wall = genie::material_from_definition(make("ImposterWallMaterial", {{"page", "3"}}), "wall3material");
    CHECK(wall.texture == "walls_3_txtr" && wall.filter == Filter::Point);
    CHECK(wall.alpha_test && std::abs(wall.alpha_ref - 64.0f / 255.0f) < 1e-6f);
    CHECK(wall.blend == Blend::Premultiplied && wall.blend_with_opaque && !wall.lighting);
    auto slice = genie::material_from_definition(make("ImposterDualPackedSliceMaterial", {{"page", "0"}}), "slicepage0material");
    CHECK(slice.texture == "slices_0_txtr" && slice.filter == Filter::Point && slice.blend_with_opaque);
    CHECK(std::abs(slice.alpha_ref - 127.0f / 255.0f) < 1e-6f);
    // Roofs and ground: bilinear, clamped, no mipmaps; roofs from both sides.
    auto roof = genie::material_from_definition(make("ImposterRoofMaterial", {}), "roofmaterial");
    CHECK(roof.filter == Filter::Bilinear && roof.clamp_uv && roof.position_uv && !roof.cull_back_faces && roof.blend == Blend::None);
    auto ground = genie::material_from_definition(make("ImposterTerrainMaterial", {}), "terrainmaterial");
    CHECK(ground.filter == Filter::Bilinear && ground.clamp_uv && ground.blend == Blend::Premultiplied && !ground.blend_with_opaque);
    // Everything else keeps its mipmaps.
    auto plain = genie::material_from_definition(make("StandardMaterial", {{"stdMatBaseTextureName", "t"}}), "t");
    CHECK(plain.filter == Filter::Mipmapped && !plain.clamp_uv && !plain.blend_with_opaque);
}

TEST_CASE("an animation that bends the spine by itself is made for a seat")
{
    SimSkeleton sk;
    for (const char* name : {"root_rot", "spine0", "head"}) {
        SimSkeleton::Bone b;
        b.name = name;
        b.parent = static_cast<int>(sk.bones.size()) - 1;
        if (b.parent > 0) b.local.t[2] = 1; // the head, above the spine
        sk.bones.push_back(b);
    }
    const auto bent = [&](float degrees) {
        Animation a;
        a.duration_ticks = 100;
        a.targets = {"*"};
        AnimationChannel spine;
        spine.name = "spine0";
        spine.target = 0;
        spine.attribute = AnimationChannel::Rotation;
        spine.kind = AnimationChannel::EulerDegrees;
        spine.components = {{{0, degrees}}, {{0, 0}}, {{0, 0}}};
        a.channels.push_back(spine);
        return keyed_for_a_seat(sk, a);
    };
    CHECK(!bent(0));
    CHECK(!bent(10)); // as far as one made for standing goes
    CHECK(bent(25));
}

TEST_CASE("a mirrored pose swaps left and right bones, reflected across X")
{
    CHECK(mirrored_bone("l_hand") == "r_hand");
    CHECK(mirrored_bone("r_hand_grip") == "l_hand_grip");
    CHECK(mirrored_bone("spine0") == "spine0");
    SimSkeleton sk;
    for (const char* name : {"root", "l_hand", "r_hand"}) {
        SimSkeleton::Bone b;
        b.name = name;
        sk.bones.push_back(b);
    }
    std::vector<SimTransform> pose(3);
    pose[0].m[0][3] = 0.5f;  // the root off to one side
    pose[1].m[0][3] = 0.25f; // the left hand out
    pose[1].m[1][3] = 1.0f;
    pose[1].m[0][1] = 0.6f;  // and turned
    pose[1].m[1][0] = -0.6f;
    mirror_pose(sk, pose);
    CHECK(std::fabs(pose[0].m[0][3] + 0.5f) < 1e-6f);
    // The right hand is where the left was, reflected; the left where the right was.
    CHECK(std::fabs(pose[2].m[0][3] + 0.25f) < 1e-6f);
    CHECK(std::fabs(pose[2].m[1][3] - 1.0f) < 1e-6f);
    CHECK(std::fabs(pose[2].m[0][1] + 0.6f) < 1e-6f);
    CHECK(std::fabs(pose[2].m[1][0] - 0.6f) < 1e-6f);
    CHECK(std::fabs(pose[1].m[0][3]) < 1e-6f);
    const RootPlacement r = mirrored(RootPlacement{0.3f, 0.4f, 0.5f, true});
    CHECK(std::fabs(r.x + 0.3f) < 1e-6f && std::fabs(r.y - 0.4f) < 1e-6f && std::fabs(r.yaw + 0.5f) < 1e-6f);
}
