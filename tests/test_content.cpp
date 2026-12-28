#include "test_framework.h"

#include "content/buy_catalog.h"
#include "content/dbpf.h"
#include "content/file_pool.h"
#include "content/image.h"
#include "content/lot_architecture.h"
#include "content/neighborhood.h"
#include "content/neighborhood_households.h"
#include "content/refpack.h"
#include "content/resource_index.h"
#include "content/sim.h"
#include "content/string_table.h"

#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

using namespace genie;

namespace {

void put32(std::vector<uint8_t>& v, size_t at, uint32_t x)
{
    if (v.size() < at + 4) v.resize(at + 4);
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (8 * i));
}
void push32(std::vector<uint8_t>& v, uint32_t x) { put32(v, v.size(), x); }

// Builds a small DBPF 1.1 / index 7.1 package in memory.
// Resources: {key, data, compressed_stream_or_empty}
struct TestResource {
    ResourceKey key;
    std::vector<uint8_t> stored;
    uint32_t uncompressed_size = 0; // non-zero => listed in DIR
};

std::vector<uint8_t> build_package(const std::vector<TestResource>& res)
{
    std::vector<uint8_t> f(96, 0);
    std::memcpy(f.data(), "DBPF", 4);
    put32(f, 4, 1);
    put32(f, 8, 1);
    put32(f, 0x20, 7);

    std::vector<std::pair<uint32_t, uint32_t>> places;
    for (auto& r : res) {
        places.emplace_back(static_cast<uint32_t>(f.size()), static_cast<uint32_t>(r.stored.size()));
        f.insert(f.end(), r.stored.begin(), r.stored.end());
    }
    // DIR
    std::vector<uint8_t> dir;
    for (auto& r : res) {
        if (!r.uncompressed_size) continue;
        push32(dir, r.key.type); push32(dir, r.key.group); push32(dir, r.key.instance); push32(dir, r.uncompressed_size);
    }
    const uint32_t dir_off = static_cast<uint32_t>(f.size());
    f.insert(f.end(), dir.begin(), dir.end());

    const uint32_t index_off = static_cast<uint32_t>(f.size());
    for (size_t i = 0; i < res.size(); ++i) {
        push32(f, res[i].key.type); push32(f, res[i].key.group); push32(f, res[i].key.instance);
        push32(f, places[i].first); push32(f, places[i].second);
    }
    push32(f, type_ids::Directory); push32(f, type_ids::Directory); push32(f, 0x286B1F03);
    push32(f, dir_off); push32(f, static_cast<uint32_t>(dir.size()));

    const uint32_t count = static_cast<uint32_t>(res.size() + 1);
    put32(f, 0x24, count);
    put32(f, 0x28, index_off);
    put32(f, 0x2C, count * 20);
    put32(f, 0x3C, 1);
    return f;
}

std::vector<uint8_t> bytes(const char* s) { return std::vector<uint8_t>(s, s + std::strlen(s)); }

// RefPack stream for "abcabcabcabcX": 3 literals, copy 9 at offset 3, then 1 literal + stop.
std::vector<uint8_t> sample_refpack()
{
    return {
        0x10, 0xFB, 0x00, 0x00, 0x0D,  // header, 13 bytes out
        // 2-byte op: literal=3, copy=(b0&0x1C>>2)+3=9 -> (6<<2)=0x18, offset-1 = 2
        0x18 | 0x03, 0x02, 'a', 'b', 'c',
        0xFD, 'X',                     // stop with 1 literal
    };
}

} // namespace

TEST_CASE("refpack decodes literals and overlapping copies")
{
    std::string err;
    auto out = refpack::decompress(sample_refpack(), err);
    CHECK(out.has_value());
    CHECK(std::string(out->begin(), out->end()) == "abcabcabcabcX");
}

TEST_CASE("refpack decodes long literal runs")
{
    // 0xE0 => 4 literals, then stop with 0 literals.
    std::vector<uint8_t> s = {0x10, 0xFB, 0x00, 0x00, 0x04, 0xE0, 'w', 'x', 'y', 'z', 0xFC};
    std::string err;
    auto out = refpack::decompress(s, err);
    CHECK(out.has_value() && std::string(out->begin(), out->end()) == "wxyz");
}

TEST_CASE("refpack rejects malformed input without overrunning")
{
    std::string err;
    CHECK(!refpack::decompress(std::vector<uint8_t>{0x10, 0xFB}, err));
    // Back-reference before start of output.
    CHECK(!refpack::decompress(std::vector<uint8_t>{0x10, 0xFB, 0, 0, 5, 0x18, 0x09, 'a'}, err));
    // Claims more output than the stream provides.
    CHECK(!refpack::decompress(std::vector<uint8_t>{0x10, 0xFB, 0, 1, 0, 0xFD, 'a'}, err));
    CHECK(!refpack::has_header(std::vector<uint8_t>{'D', 'B', 'P', 'F'}));
}

TEST_CASE("dbpf reads plain and compressed resources")
{
    auto rp = sample_refpack();
    std::vector<uint8_t> stored(4, 0);
    put32(stored, 0, static_cast<uint32_t>(rp.size() + 4));
    stored.insert(stored.end(), rp.begin(), rp.end());

    const ResourceKey plain{0x11111111, 2, 3, 0};
    const ResourceKey packed{0x22222222, 4, 5, 0};
    auto file = build_package({{plain, bytes("hello"), 0}, {packed, stored, 13}});

    std::string err;
    auto pkg = DbpfPackage::from_memory(file, err);
    CHECK(pkg.has_value());
    if (!pkg) return;
    CHECK(pkg->entries().size() == 3);

    auto* e1 = pkg->find(plain);
    CHECK(e1 && !e1->compressed);
    auto d1 = pkg->read(*e1, err);
    CHECK(d1 && std::string(d1->begin(), d1->end()) == "hello");

    auto* e2 = pkg->find(packed);
    CHECK(e2 && e2->compressed && e2->uncompressed_size == 13);
    auto d2 = pkg->read(*e2, err);
    CHECK(d2 && std::string(d2->begin(), d2->end()) == "abcabcabcabcX");
}

TEST_CASE("dbpf rejects bad files")
{
    std::string err;
    CHECK(!DbpfPackage::from_memory(bytes("not a package"), err));
    auto file = build_package({{ResourceKey{1, 2, 3, 0}, bytes("x"), 0}});
    put32(file, 0x28, 0xFFFFFF00); // index offset past end
    CHECK(!DbpfPackage::from_memory(file, err));
}

TEST_CASE("resource index lets later packages override earlier ones")
{
    const ResourceKey k{0x33333333, 1, 1, 0};
    std::string err;
    ResourceIndex index;
    index.add_package(std::move(*DbpfPackage::from_memory(build_package({{k, bytes("base"), 0}}), err)));
    index.add_package(std::move(*DbpfPackage::from_memory(build_package({{k, bytes("patch"), 0}}), err)));
    auto d = index.read(k, err);
    CHECK(d && std::string(d->begin(), d->end()) == "patch");
    CHECK(index.stats().unique_keys == 1);
    CHECK(index.stats().resources == 2);
    CHECK(index.keys_of_type(0x33333333).size() == 1);
    CHECK(!index.read(ResourceKey{9, 9, 9, 0}, err));
}

TEST_CASE("resource index tracks which pack each resource came from")
{
    const ResourceKey shared{0x33333333, 1, 1, 0}, own{0x33333333, 1, 2, 0};
    std::string err;
    ResourceIndex index;
    index.add_package(std::move(*DbpfPackage::from_memory(build_package({{shared, bytes("base"), 0}}), err)), 0);
    index.add_package(std::move(*DbpfPackage::from_memory(build_package({{shared, bytes("ep"), 0}, {own, bytes("x"), 0}}), err)), 5);
    // A second package in the same pack doesn't count as a pack override.
    index.add_package(std::move(*DbpfPackage::from_memory(build_package({{own, bytes("y"), 0}}), err)), 5);
    CHECK(index.find(shared)->layer == 5);
    CHECK(index.find(own)->layer == 5);
    auto d = index.read(own, err);
    CHECK(d && std::string(d->begin(), d->end()) == "y");
    CHECK(index.stats().overridden == 1);
}

TEST_CASE("string table parses and falls back to English")
{
    std::vector<uint8_t> d(64, 0);
    std::memcpy(d.data(), "Test", 4);
    d.push_back(0xFD); d.push_back(0xFF); // format
    d.push_back(3); d.push_back(0);       // count
    auto add = [&](uint8_t lang, const char* v) {
        d.push_back(lang);
        d.insert(d.end(), v, v + std::strlen(v) + 1);
        d.push_back(0);
    };
    add(1, "One");
    add(1, "Two");
    add(3, "Un");
    std::string err;
    auto t = StringTable::parse(d, err);
    CHECK(t.has_value());
    CHECK(t->name == "Test");
    CHECK(t->count(1) == 2);
    CHECK(t->get(1) == std::optional<std::string>("Two"));
    CHECK(t->get(0, 3) == std::optional<std::string>("Un"));
    CHECK(t->get(1, 3) == std::optional<std::string>("Two"));
    d.pop_back();
    d.pop_back();
    CHECK(!StringTable::parse(d, err));
}

TEST_CASE("image format detection and decoding")
{
    // 1x1 uncompressed 32-bit TGA.
    std::vector<uint8_t> tga(18, 0);
    tga[2] = 2; tga[12] = 1; tga[14] = 1; tga[16] = 32; tga[17] = 0x28;
    tga.insert(tga.end(), {0x10, 0x20, 0x30, 0xFF}); // BGRA
    CHECK(detect_image_format(tga) == ImageFormat::Tga);
    std::string err;
    auto img = decode_image(tga, err);
    CHECK(img && img->width == 1 && img->height == 1);
    CHECK(img && img->rgba[0] == 0x30 && img->rgba[2] == 0x10);

    CHECK(detect_image_format(std::vector<uint8_t>{0xFF, 0xD8, 0xFF, 0xE0}) == ImageFormat::Jpeg);
    CHECK(detect_image_format(std::vector<uint8_t>{'B', 'M', 0, 0}) == ImageFormat::Bmp);
}

TEST_CASE("index handles more packages than the OS allows open at once")
{
    const auto dir = std::filesystem::temp_directory_path() / "genie_many_packages";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    constexpr uint32_t kCount = 700;
    for (uint32_t i = 0; i < kCount; ++i) {
        auto bytes_out = build_package({{ResourceKey{0x44444444, 0, i, 0}, bytes("data"), 0}});
        std::ofstream(dir / std::format("p{:04}.package", i), std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes_out.data()), static_cast<std::streamsize>(bytes_out.size()));
    }
    ResourceIndex index;
    std::vector<std::string> failures;
    index.add_directory(dir, failures);
    CHECK(failures.empty());
    CHECK(index.stats().packages == kCount);
    std::string err;
    for (uint32_t i = 0; i < kCount; i += 97) {
        auto d = index.read(ResourceKey{0x44444444, 0, i, 0}, err);
        CHECK(d && std::string(d->begin(), d->end()) == "data");
    }
    CHECK(file_pool::open_count() <= file_pool::kMaxOpenFiles);
    file_pool::close_all();
    std::filesystem::remove_all(dir);
}

#include "content/neighborhood.h"

TEST_CASE("neighborhood info parses old and new versions")
{
    auto make = [](uint32_t version, const char* prefix, uint32_t id, uint32_t type, const char* sub) {
        std::vector<uint8_t> d;
        push32(d, version);
        push32(d, static_cast<uint32_t>(std::strlen(prefix)));
        d.insert(d.end(), prefix, prefix + std::strlen(prefix));
        push32(d, id);
        if (version >= 5) {
            push32(d, type);
            push32(d, static_cast<uint32_t>(std::strlen(sub)));
            d.insert(d.end(), sub, sub + std::strlen(sub));
        }
        return d;
    };
    std::string err;
    auto v3 = NeighborhoodInfo::parse(make(3, "N001", 7, 0, ""), err);
    CHECK(v3 && v3->prefix == "N001" && v3->id == 7 && v3->type == NeighborhoodType::Main);
    auto v6 = NeighborhoodInfo::parse(make(6, "N002", 9, 2, "C001"), err);
    CHECK(v6 && v6->type == NeighborhoodType::Campus && v6->sub_prefix == "C001");
    auto bad = make(6, "N002", 9, 2, "C001");
    bad.resize(10);
    CHECK(!NeighborhoodInfo::parse(bad, err));
    // Length prefix larger than the data must not overrun.
    std::vector<uint8_t> huge;
    push32(huge, 1);
    push32(huge, 0xFFFFFFF0);
    CHECK(!NeighborhoodInfo::parse(huge, err));
}

#include "content/terrain.h"

TEST_CASE("neighborhood terrain parses header and height grid")
{
    auto str = [](std::vector<uint8_t>& d, const char* s) {
        push32(d, static_cast<uint32_t>(std::strlen(s)));
        d.insert(d.end(), s, s + std::strlen(s));
    };
    auto f32 = [](std::vector<uint8_t>& d, float f) {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        push32(d, u);
    };
    std::vector<uint8_t> d;
    push32(d, type_ids::NeighborhoodTerrain);
    push32(d, 4);
    push32(d, 2); // width tiles
    push32(d, 2); // height tiles
    f32(d, 312.5f);
    str(d, "Temperate");
    push32(d, 0x12345678); // array id
    push32(d, 1);          // array version
    str(d, "heights");
    push32(d, 3);
    push32(d, 3);
    for (int i = 0; i < 9; ++i) f32(d, 300.0f + i);

    std::string err;
    auto t = NeighborhoodTerrain::parse(d, err);
    CHECK(t.has_value());
    if (!t) return;
    CHECK(t->terrain_type == "Temperate");
    CHECK(t->sea_level == 312.5f);
    CHECK(t->grid_w == 3 && t->grid_h == 3);
    CHECK(t->height_at(0, 0) == 300.0f);
    CHECK(t->height_at(2, 0) == 302.0f);
    CHECK(t->height_at(0, 1) == 303.0f);
    CHECK(t->height_at(2, 2) == 308.0f);

    d.resize(d.size() - 8);
    CHECK(!NeighborhoodTerrain::parse(d, err));
    std::vector<uint8_t> wrong;
    push32(wrong, 0xDEADBEEF);
    CHECK(!NeighborhoodTerrain::parse(wrong, err));
}

#include "content/lot_fences.h"
#include "content/lot_terrain.h"

namespace {
void put_u32(std::vector<uint8_t>& b, uint32_t v)
{
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void put_f32(std::vector<uint8_t>& b, float f)
{
    uint32_t v;
    std::memcpy(&v, &f, 4);
    put_u32(b, v);
}
void put_name(std::vector<uint8_t>& b, const char* s)
{
    b.push_back(static_cast<uint8_t>(std::strlen(s)));
    b.insert(b.end(), s, s + std::strlen(s));
}
} // namespace

TEST_CASE("lot 2D arrays and fence post layers parse")
{
    std::vector<uint8_t> a(64, 0);
    put_u32(a, genie::type_ids::Lot2DArray);
    put_u32(a, 1);
    put_name(a, "c2DArray");
    put_u32(a, 3);
    put_u32(a, 2);
    for (int i = 0; i < 6; ++i) a.push_back(static_cast<uint8_t>(i * 10));
    std::string error;
    auto grid = genie::Array2D::parse(a, error);
    CHECK(grid && grid->width == 3 && grid->height == 2 && grid->element_size == 1 && grid->data[4] == 40);

    std::vector<uint8_t> p(64, 0);
    put_u32(p, genie::type_ids::LotFencePosts);
    put_u32(p, 1);
    put_name(p, "cFencePostLayer");
    put_u32(p, 2);
    for (int i = 0; i < 2; ++i) {
        put_u32(p, 0);
        put_f32(p, 3.0f + i);
        put_f32(p, 5.0f);
        put_u32(p, 0x1234);
    }
    auto posts = genie::FencePost::parse_all(p, error);
    CHECK(posts && posts->size() == 2 && (*posts)[1].x == 4.0f && (*posts)[1].guid == 0x1234);
    p.resize(p.size() - 4);
    CHECK(!genie::FencePost::parse_all(p, error));
}

TEST_CASE("fence rails stretch along their lines and posts stand on the ground")
{
    genie::LotArchitecture arch;
    arch.elevation.width = arch.elevation.height = 3;
    arch.elevation.depth = 1;
    arch.elevation.element_size = 4;
    arch.elevation.data.resize(9 * 4);
    const float raised = 0.5f;
    std::memcpy(arch.elevation.data.data() + ((1 * 3) + 1) * 4, &raised, 4); // corner (1, 1)
    arch.wall_graph.positions = {{1, 0, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 0}, {4, 2, 2, 0}};
    arch.wall_graph.lines = {{10, 1, 0, 2, 0}, {11, 2, 0, 3, 0}, {12, 3, 0, 4, 0}, {13, 1, 0, 2, 0}};
    arch.wall_layer.walls[10] = {10, 0x5000, 0xFFFF, 0xFFFF};
    arch.wall_layer.walls[11] = {11, 0x5000, 0xFFFF, 0xFFFF};
    arch.wall_layer.walls[12] = {12, 0x5000, 0xFFFF, 0xFFFF};
    arch.wall_layer.walls[13] = {13, genie::WallLayer::Normal, 0, 0}; // a wall, not a fence
    std::unordered_map<uint32_t, genie::FenceStyle> styles{{0x5000, {"rail", "diag", "post"}}};
    const std::vector<genie::FencePost> posts{{0, 1, 1, 0x5000}, {0, 2, 2, 0x9999}};

    const auto pieces = genie::build_fences(arch, posts, styles);
    CHECK(pieces.size() == 4);
    if (pieces.size() != 4) return;
    // Along +x: no turn, no rise.
    CHECK(pieces[0].model == "rail" && pieces[0].transform[0] == 1 && pieces[0].transform[1] == 0 && pieces[0].transform[2] == 0);
    // Along +y up a slope: X turns to +y and rises with the ground; Y points to -x.
    CHECK(pieces[1].transform[1] == 1 && pieces[1].transform[2] == raised && pieces[1].transform[4] == -1);
    // Across a diagonal: the diagonal model, scaled so its span reaches (2, 2).
    CHECK(pieces[2].model == "diag" && std::abs(pieces[2].transform[0] * 1.41421356f - 1) < 1e-4f);
    CHECK(pieces[2].transform[14] == raised);
    // The post of a known style stands on its raised corner.
    CHECK(pieces[3].model == "post" && pieces[3].transform[12] == 1 && pieces[3].transform[14] == raised);

    // A gate in the first line's middle takes the place of its rail; the posts stay.
    const auto gated = genie::build_fences(arch, posts, styles, {{0.5f, 0.0f, 0.0f}});
    CHECK(gated.size() == 3);
    CHECK(gated.size() == 3 && gated[0].transform[13] == 0 && gated[0].transform[12] == 1 && gated[2].model == "post");
}

#include "content/lot_walkmap.h"

namespace {
// A flat lot `w` x `h` tiles with `levels` storeys 3 apart; upper storeys floored where `floored` says.
genie::LotArchitecture flat_lot(int w, int h, int levels, const std::function<bool(int, int, int)>& floored = {})
{
    genie::LotArchitecture arch;
    auto& pat = arch.floor_patterns;
    pat.width = w, pat.height = h, pat.depth = levels, pat.element_size = 8;
    pat.data.assign(static_cast<size_t>(w) * h * levels * 8, 0);
    auto& el = arch.elevation;
    el.width = w + 1, el.height = h + 1, el.depth = levels, el.element_size = 4;
    el.data.assign(static_cast<size_t>(w + 1) * (h + 1) * levels * 4, 0);
    for (int l = 0; l < levels; ++l) {
        for (int x = 0; x <= w; ++x) {
            for (int y = 0; y <= h; ++y) {
                const float z = 3.0f * l;
                std::memcpy(el.data.data() + ((static_cast<size_t>(l) * (w + 1) + x) * (h + 1) + y) * 4, &z, 4);
                if (l > 0 && x < w && y < h && floored && floored(l, x, y)) pat.data[((static_cast<size_t>(l) * w + x) * h + y) * 8] = 1;
            }
        }
    }
    return arch;
}
} // namespace

TEST_CASE("Sims route around walls, through doors and past objects")
{
    auto arch = flat_lot(4, 3, 1);
    // A wall along x = 2 from y = 0 to y = 3, with a door at y = 1.
    arch.wall_graph.positions = {{1, 2, 0, 0}, {2, 2, 3, 0}};
    arch.wall_graph.lines = {{7, 1, 0, 2, 0}};
    arch.wall_layer.walls[7] = {7, genie::WallLayer::Normal, 0, 0};
    genie::LotWalkMap::Footprint table;
    table.min[0] = -0.4f, table.min[1] = -0.4f, table.max[0] = 0.4f, table.max[1] = 0.4f;
    table.transform[12] = 0.5f, table.transform[13] = 2.5f; // on tile (0, 2)
    const genie::LotWalkMap map(arch, {table}, {{0, 1, 1, 2, 1}});

    CHECK(!map.walkable(0, 0, 2) && map.walkable(0, 0, 1));
    CHECK(!map.can_step(0, 1, 0, 1, 0) && map.can_step(0, 1, 1, 1, 0));
    const auto path = map.find_path(0, {0.5f, 0.5f}, 0, {3.5f, 0.5f});
    CHECK(!path.empty() && path.back().x == 3.5f && path.back().y == 0.5f);
    bool through_door = false;
    for (const auto& p : path) through_door = through_door || (p.y > 1 && p.y < 2);
    CHECK(through_door);
    // Unreachable: the nearest reachable point instead.
    const auto blocked = map.find_path(0, {0.5f, 0.5f}, 0, {0.5f, 2.5f});
    CHECK(!blocked.empty() && blocked.back().y < 2);
}

TEST_CASE("a pool is swum in, not walked on, and only its ladder joins it to the land")
{
    // A pool over tiles (2..4, 1..3): its floor is a level below the ground's.
    auto arch = flat_lot(8, 5, 2);
    arch.base_floor = -1;
    for (int x = 2; x <= 4; ++x) {
        for (int y = 1; y <= 3; ++y) arch.floor_patterns.data[static_cast<size_t>(x * 5 + y) * 8] = 1;
    }
    const genie::LotWalkMap map(arch, {}, {});
    CHECK(map.water_tiles() == 9);
    CHECK(map.water(1, 3, 2) && !map.walkable(1, 3, 2));
    CHECK(!map.water(1, 1, 2) && map.walkable(1, 1, 2));
    CHECK(map.can_step(1, 2, 2, 1, 0) && !map.can_step(1, 1, 2, 1, 0) && !map.can_step(1, 4, 2, 1, 0));
    // On land, round it; in the water, straight on.
    const auto round = map.find_path(1, {1.5f, 2.5f}, 1, {6.5f, 2.5f});
    CHECK(!round.empty() && round.back().x == 6.5f);
    for (const auto& p : round) CHECK(!map.water(1, static_cast<int>(p.x), static_cast<int>(p.y)));
    const auto swim = map.find_path(1, {2.5f, 1.5f}, 1, {4.5f, 3.5f});
    CHECK(!swim.empty() && swim.back().x == 4.5f && swim.back().y == 3.5f);
    // Never from one to the other.
    const auto out = map.find_path(1, {3.5f, 2.5f}, 1, {6.5f, 2.5f});
    CHECK(out.empty() || map.water(1, static_cast<int>(out.back().x), static_cast<int>(out.back().y)));
}

TEST_CASE("Sims go through a door in a diagonal wall")
{
    auto arch = flat_lot(4, 4, 1);
    // From corner to corner of the lot, with a door on tile (1, 1).
    arch.wall_graph.positions = {{1, 0, 0, 0}, {2, 4, 4, 0}};
    arch.wall_graph.lines = {{7, 1, 0, 2, 0}};
    arch.wall_layer.walls[7] = {7, genie::WallLayer::Normal, 0, 0};
    const auto shut = genie::LotWalkMap(arch, {}, {}).find_path(0, {3.5f, 0.5f}, 0, {0.5f, 3.5f});
    CHECK(shut.empty() || shut.back().x > shut.back().y);

    std::vector<genie::LotWalkMap::Passage> door;
    genie::LotWalkMap::add_passages(door, "doorQuaintDiagonal", 1.5f, 1.5f, 0, 0);
    const genie::LotWalkMap map(arch, {}, door);
    CHECK(map.walkable(0, 1, 1) && !map.walkable(0, 2, 2));
    const auto path = map.find_path(0, {3.5f, 0.5f}, 0, {0.5f, 3.5f});
    CHECK(!path.empty() && path.back().x == 0.5f && path.back().y == 3.5f);
}

TEST_CASE("Sims walk through flowers when they must, and round them otherwise")
{
    const auto arch = flat_lot(5, 3, 1);
    genie::LotWalkMap::Footprint flower;
    flower.min[0] = flower.min[1] = -0.4f, flower.max[0] = flower.max[1] = 0.4f;
    flower.transform[12] = 2.5f, flower.transform[13] = 1.5f;
    flower.walked_over = genie::LotWalkMap::walked_over("flowerPoppy");
    CHECK(flower.walked_over && !genie::LotWalkMap::walked_over("chairLiving"));
    const genie::LotWalkMap map(arch, {flower}, {});
    const auto to_it = map.find_path(0, {0.5f, 1.5f}, 0, {2.5f, 1.5f});
    CHECK(!to_it.empty() && to_it.back().x == 2.5f && to_it.back().y == 1.5f);
    CHECK(map.find_path(0, {0.5f, 1.5f}, 0, {4.5f, 1.5f}).size() > 1);
}

TEST_CASE("Sims keep their shoulders out of corners")
{
    auto arch = flat_lot(5, 5, 1);
    // A wall along y = 2 from x = 0 to x = 2: its end is a corner to go round.
    arch.wall_graph.positions = {{1, 0, 2, 0}, {2, 2, 2, 0}};
    arch.wall_graph.lines = {{7, 1, 0, 2, 0}};
    arch.wall_layer.walls[7] = {7, genie::WallLayer::Normal, 0, 0};
    const genie::LotWalkMap map(arch, {}, {});
    CHECK(map.clearance(0, {1.5f, 2.1f}) < 0.11f);
    CHECK(map.clearance(0, {3.5f, 3.5f}) >= genie::LotWalkMap::kBody);
    const auto path = map.find_path(0, {1.5f, 1.5f}, 0, {1.5f, 2.5f});
    CHECK(!path.empty() && path.back().x == 1.5f && path.back().y == 2.5f);
    float nearest = 1e9f;
    genie::LotWalkMap::Point from{1.5f, 1.5f};
    for (const auto& p : path) {
        for (int i = 0; i <= 20; ++i) {
            const float t = static_cast<float>(i) / 20;
            nearest = std::min(nearest, map.clearance(0, {from[0] + (p.x - from[0]) * t, from[1] + (p.y - from[1]) * t}));
        }
        from = {p.x, p.y};
    }
    CHECK(nearest > genie::LotWalkMap::kBody - 0.03f);
}

TEST_CASE("Sims climb straight staircases to the floor above")
{
    // One tile wide, six long; the upper floor is only past the stairs.
    auto arch = flat_lot(1, 6, 2, [](int, int, int y) { return y == 5; });
    genie::LotWalkMap::StairPiece stairs;
    stairs.x = 0.5f, stairs.y = 1.5f, stairs.z = 0, stairs.straight = true, stairs.yaw = 0; // climbing +y
    const genie::LotWalkMap map(arch, {}, {}, {stairs});
    CHECK(map.flights().size() == 1);
    CHECK(!map.walkable(0, 0, 2));
    const auto path = map.find_path(0, {0.5f, 0.5f}, 1, {0.5f, 5.5f});
    CHECK(!path.empty() && path.back().level == 1 && path.back().z == 3.0f);
    bool climbed = false;
    for (const auto& p : path) climbed = climbed || (p.climb && p.z == 3.0f);
    CHECK(climbed);
}

namespace {

// A text list (STR#, or a CTSS) of US English strings.
std::vector<uint8_t> text_list(const std::vector<std::string>& values)
{
    std::vector<uint8_t> d(64, 0);
    d.push_back(0xFD), d.push_back(0xFF); // format
    d.push_back(static_cast<uint8_t>(values.size())), d.push_back(0);
    for (const std::string& v : values) {
        d.push_back(1);
        d.insert(d.end(), v.begin(), v.end());
        d.push_back(0);
        d.push_back(0); // no description
    }
    return d;
}

// An object definition with the catalog's fields set.
std::vector<uint8_t> object_definition(uint32_t guid, int price, uint16_t function, uint16_t subsort, uint16_t build_type = 0,
    uint16_t build_subsort = 0)
{
    std::vector<uint8_t> d(64 + 0x70 * 2, 0);
    auto word = [&](size_t i, uint16_t v) { d[64 + i * 2] = static_cast<uint8_t>(v), d[64 + i * 2 + 1] = static_cast<uint8_t>(v >> 8); };
    word(genie::objd_field::Guid, static_cast<uint16_t>(guid));
    word(genie::objd_field::Guid + 1, static_cast<uint16_t>(guid >> 16));
    word(genie::objd_field::Price, static_cast<uint16_t>(price));
    word(genie::objd_field::FunctionSort, function);
    word(genie::objd_field::FunctionSubsort, subsort);
    word(genie::objd_field::CatalogStrings, 2000);
    word(genie::objd_field::RatingHunger + 1, 6); // comfort
    word(genie::objd_field::BuildType, build_type);
    word(genie::objd_field::BuildSubsort, build_subsort);
    return d;
}

} // namespace

TEST_CASE("the buy catalog lists what's sold, cheapest first, with names, sorts and models")
{
    using namespace genie;
    const uint32_t chair = 0x7F000001, part = 0x7F000002, door = 0x7F000003;
    const std::string floor = R"(<?xml version="1.0"?><cGZPropertySetString>
<AnyUint32 key="cost" type="0xeb61e4f7">3</AnyUint32>
<AnyString key="description" type="0x0b8bea18">Soft.</AnyString>
<AnyUint32 key="guid" type="0xeb61e4f7">4660</AnyUint32>
<AnyString key="material" type="0x0b8bea18">floor_soft</AnyString>
<AnyString key="name" type="0x0b8bea18">Soft Carpet</AnyString>
<AnyString key="subsort" type="0x0b8bea18">carpet</AnyString>
<AnyString key="type" type="0x0b8bea18">floor</AnyString>
</cGZPropertySetString>)";
    std::vector<uint8_t> priced_part = object_definition(0x2223, 2000, buy_function::General, 0x01);
    priced_part[64 + objd_field::MasterId * 2] = 1; // tile 0, 1 of what is number 1 in its group
    priced_part[64 + objd_field::PartNumber * 2] = 1;
    std::string error;
    auto pkg = DbpfPackage::from_memory(build_package({
        {ResourceKey{type_ids::ObjectDefinition, chair, 0x41A7, 0}, object_definition(0x1111, 80, buy_function::Seating, 0x01), 0},
        {ResourceKey{type_ids::CatalogStrings, chair, 2000, 0}, text_list({"Dining Chair", "Sit on it."}), 0},
        {ResourceKey{type_ids::TextList, chair, 0x85, 0}, text_list({"", "chairDining"}), 0},
        // A part of a bigger object: no price, not sold on its own.
        {ResourceKey{type_ids::ObjectDefinition, part, 0x41A7, 0}, object_definition(0x2222, 0, buy_function::Seating, 0x01), 0},
        {ResourceKey{type_ids::CatalogStrings, part, 2000, 0}, text_list({"Part"}), 0},
        // A part that carries the whole's price isn't sold on its own either.
        {ResourceKey{type_ids::ObjectDefinition, part, 0x41A8, 0}, priced_part, 0},
        {ResourceKey{type_ids::ObjectDefinition, door, 0x41A7, 0}, object_definition(0x3333, 400, 0, 0, build_type::Openings, 0x01), 0},
        {ResourceKey{type_ids::CatalogStrings, door, 2000, 0}, text_list({"Front Door", "Knock knock."}), 0},
        {ResourceKey{type_ids::TextList, door, 0x85, 0}, text_list({"", "doorFront"}), 0},
        {ResourceKey{type_ids::CatalogObject, 0x4C8CC5C0, 1, 0}, std::vector<uint8_t>(floor.begin(), floor.end()), 0},
    }), error);
    CHECK(pkg.has_value());
    if (!pkg) return;
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    const auto items = load_buy_catalog(index, 1);
    CHECK(items.size() == 3);
    if (items.size() != 3) return;
    CHECK(items[0].name == "Dining Chair" && items[0].price == 80 && !items[0].build);
    CHECK(items[0].model == "chairDining" && items[0].description == "Sit on it.");
    CHECK(items[0].function_sort == buy_function::Seating && items[0].function_subsort == 0x01 && items[0].ratings[1] == 6);
    // Build mode's after Buy mode's, cheapest first.
    CHECK(items[1].build && items[1].kind == BuyItem::Kind::Floor && items[1].name == "Soft Carpet" && items[1].price == 3);
    CHECK(items[1].material == "floor_soft" && items[1].subsort == "carpet");
    CHECK(items[2].build && items[2].kind == BuyItem::Kind::Object && items[2].build_type == build_type::Openings && items[2].model == "doorFront");
}

#include "content/lot_openings.h"
#include "content/object_state.h"

TEST_CASE("arched doors and windows are openings; a wedding arch is not")
{
    CHECK(is_opening_name("doorValueArch"));
    CHECK(is_opening_name("windowColonialTallArch"));
    CHECK(is_opening_name("fenceGateWood"));
    CHECK(!is_opening_name("weddingArchPlastic"));
    CHECK(!is_opening_name("sinkCounterValue"));
}

TEST_CASE("doors and gates swing open; windows do not")
{
    CHECK(swings_open("doorSingleValue"));
    CHECK(swings_open("fencePicketGate"));
    CHECK(swings_open("!fenceDeckAgedWoodGateTwoTile"));
    CHECK(!swings_open("windowColonialTallArch"));
    CHECK(!swings_open("fencePicket"));
}

TEST_CASE("a container slot names the bone that holds what sits in it")
{
    // A SLOT like a counter's: slot items are 78 bytes, the bone index at 70.
    // Container slots (type 0) are counted; routing slots (type 3) are not.
    std::vector<uint8_t> slot(64, 0);
    push32(slot, 0);
    push32(slot, 0x47);
    slot.insert(slot.end(), {'T', 'O', 'L', 'S'});
    const std::vector<std::pair<uint16_t, int32_t>> items = {{0, 0}, {3, 1}, {0, 3}, {0, 2}};
    push32(slot, static_cast<uint32_t>(items.size()));
    for (const auto& [type, bone] : items) {
        std::vector<uint8_t> item(78, 0);
        item[0] = static_cast<uint8_t>(type);
        put32(item, 58, static_cast<uint32_t>(4 + bone)); // the kind of place it is
        put32(item, 70, static_cast<uint32_t>(bone));
        slot.insert(slot.end(), item.begin(), item.end());
    }
    // Its "Model - Bones" list: a bone, a list of routing bones, the model's root (empty), another bone.
    std::vector<uint8_t> names(64, 0);
    names.push_back(0xFD); names.push_back(0xFF);
    names.push_back(4); names.push_back(0);
    for (const char* v : {"Slot_Counter_Std_0", "route_a,route_b", "", "slot_counter_dec_0"}) {
        names.push_back(1);
        names.insert(names.end(), v, v + std::strlen(v) + 1);
        names.push_back(0);
    }
    constexpr uint32_t group = 0x7F000001;
    std::string err;
    ResourceIndex index;
    index.add_package(std::move(*DbpfPackage::from_memory(
        build_package({{ResourceKey{0x534C4F54, group, 0x80, 0}, slot, 0}, {ResourceKey{type_ids::TextList, group, 0x90, 0}, names, 0}}), err)));
    ObjectDefinition def;
    def.group = group;
    def.fields[20] = 0x80;
    CHECK(container_slot_bone(index, def, 0) == std::optional<std::string>("slot_counter_std_0"));
    CHECK(container_slot_bone(index, def, 1) == std::optional<std::string>("slot_counter_dec_0"));
    CHECK(container_slot_bone(index, def, 2) == std::optional<std::string>(""));
    CHECK(!container_slot_bone(index, def, 3));
    CHECK(container_slot_kinds(index, def) == std::vector<int>({4, 7, 6}));
    def.fields[20] = 0x81; // no such SLOT
    CHECK(!container_slot_bone(index, def, 0));
}

TEST_CASE("a family moves from the Families bin onto an empty house lot")
{
    NeighborhoodDirectory hood;
    hood.lots = {{1, "1 Maxis Way", "", 0, 3, 3}, {2, "2 Maxis Way", "", 0, 3, 3}, {3, "Park", "", 1, 3, 3}};
    Household goth;
    goth.instance = 1;
    goth.lot = 1;
    goth.members = {0x100};
    goth.name = "Goth";
    Household jones;
    jones.instance = 2;
    jones.members = {0x200};
    jones.name = "Jones";
    hood.households = {goth, jones};

    using MoveIn = NeighborhoodDirectory::MoveIn;
    CHECK(hood.move_in_check(1) == MoveIn::Occupied);
    CHECK(hood.move_in_check(2) == MoveIn::Ok);
    CHECK(hood.move_in_check(3) == MoveIn::Community);
    CHECK(hood.move_in_check(9) == MoveIn::NoLot);
    // Not onto a lot that can't take them, and not a family already living somewhere.
    CHECK(!hood.move_in(2, 1));
    CHECK(!hood.move_in(2, 3));
    CHECK(!hood.move_in(1, 2));
    CHECK(hood.unplaced().size() == 1);

    CHECK(hood.move_in(2, 2));
    CHECK(hood.unplaced().empty());
    CHECK(hood.household_on_lot(2) && hood.household_on_lot(2)->name == "Jones");
    CHECK(hood.move_in_check(2) == MoveIn::Occupied);
    CHECK(!hood.move_in(2, 2));
}

#include "content/object_interactions.h"

TEST_CASE("an object's menu is the table its definition names, its own or its kind's")
{
    using namespace genie;
    const uint32_t own = 0x7F000001, shared = 0x7F000002;
    // One entry each (a format-0x4E table).
    auto table = [] {
        std::vector<uint8_t> d(64, 0);
        auto put = [&](uint32_t v, int bytes) {
            for (int k = 0; k < bytes; ++k) d.push_back(static_cast<uint8_t>(v >> (8 * k)));
        };
        put(0xFFFFFFFF, 4), put(0x4E, 4), put(0, 4), put(1, 2);
        put(0x1001, 2), put(0, 2); // its script, no check
        for (int k = 0; k < 7; ++k) put(0, 4);
        put(0x0C00, 2), put(0, 2), put(0, 4); // for grown-ups; the first name
        d.insert(d.end(), 34, 0);
        return d;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(build_package({
        {ResourceKey{type_ids::InteractionTable, own, 1, 0}, table(), 0},
        {ResourceKey{type_ids::InteractionStrings, own, 1, 0}, text_list({"Walk To All"}), 0},
        {ResourceKey{type_ids::InteractionTable, own, 0x80, 0}, table(), 0},
        {ResourceKey{type_ids::InteractionStrings, own, 0x80, 0}, text_list({"Hug"}), 0},
        {ResourceKey{type_ids::InteractionTable, shared, 2, 0}, table(), 0},
        {ResourceKey{type_ids::InteractionStrings, shared, 2, 0}, text_list({"Change Into"}), 0},
    }), error);
    CHECK(pkg.has_value());
    if (!pkg) return;
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    ObjectInteractions interactions(index);
    auto first = [&](uint16_t id) {
        const auto e = interactions.entries(own, shared, id, true);
        return e.empty() ? std::string() : e.front().name;
    };
    CHECK(first(1) == "Walk To All");
    CHECK(first(0x80) == "Hug");
    CHECK(first(2) == "Change Into"); // not in its own group: its kind's
    CHECK(first(0xFFFF).empty() && first(0).empty() && first(3).empty());
    CHECK(interactions.row(own, shared, 0, 0x80)->name == "Hug");
    CHECK(interactions.row(own, shared, 0)->name == "Walk To All"); // none named: the first
}

TEST_CASE("the parts of multi-tile objects are put together by where they stand")
{
    constexpr uint64_t kPiano = 7, kStall = 8;
    const auto wholes = whole_objects({
        // The one piano: ids far apart, two parts without a place.
        {184, kPiano, 1, 0x0001}, {185, kPiano, 2, 0x0101}, {201, kPiano, 3, 0x0000, true, 5.5f, 5.5f}, {206, kPiano, 4, 0x0100, true, 6.5f, 5.5f},
        // Two stalls side by side, their ids mixed up.
        {50, kStall, 5, 0, true, 10.5f, 3.5f}, {90, kStall, 6, 1, true, 10.5f, 4.5f},
        {52, kStall, 5, 0, true, 14.5f, 3.5f}, {51, kStall, 6, 1, true, 14.5f, 4.5f},
    });
    for (const int16_t id : {184, 185, 201, 206}) CHECK(wholes.at(id) == 184);
    CHECK(wholes.at(50) == 50 && wholes.at(90) == 50);
    CHECK(wholes.at(51) == 51 && wholes.at(52) == 51);
}
