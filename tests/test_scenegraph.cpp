#include "test_framework.h"

#include "content/lot.h"
#include "content/lot_architecture.h"
#include "content/lot_object.h"
#include "content/neighborhood_decorations.h"
#include "content/property_set.h"
#include "content/scenegraph.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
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
    w.u32(0);

    std::string error;
    auto obj = LotObject::parse(w.b, error);
    CHECK(obj.has_value());
    if (!obj) return;
    CHECK(obj->kind == "cAnimatable" && obj->resource == "chair_fancy");
    CHECK(obj->position[0] == 1.5f && obj->position[2] == 0.25f && obj->rotation[3] == 0.7071f);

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
    // Two wall faces per side (4 triangles each) plus one end cap (2 triangles).
    CHECK(a == 10 && b == 10);
    CHECK(top == 12);
    CHECK(highest == kWallHeight);
    // Both walls' outer faces reach the same outside corner (bottom and top vertices).
    CHECK(corner_hits == 4);
}
