#include "test_framework.h"

#include "content/dbpf.h"
#include "content/file_pool.h"
#include "content/image.h"
#include "content/refpack.h"
#include "content/resource_index.h"
#include "content/string_table.h"

#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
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
