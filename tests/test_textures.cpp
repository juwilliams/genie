#include "test_framework.h"

#include "content/dxt.h"
#include "content/hash.h"
#include "content/scenegraph_texture.h"

#include <cstring>
#include <vector>

using namespace genie;

TEST_CASE("name hashes match the reference CRC variants")
{
    // Vectors computed with an independent Python implementation.
    CHECK(instance_hash("hello_txtr") == 0xFF52E515u);
    CHECK(instance_high_hash("hello_txtr") == 0x676BC824u);
    // Trimmed and lower-cased before hashing.
    CHECK(instance_hash("  HELLO_TXTR ") == 0xFF52E515u);
    CHECK(instance_hash("Some_Name  ") == 0xFF44B438u);
    CHECK(instance_high_hash("Some_Name  ") == 0x429EAA1Fu);
    CHECK(crc24("") == 0xB704CEu);
    CHECK(crc32_mpeg2("") == 0xFFFFFFFFu);
    auto k = key_from_name("hello_txtr", group_ids::Scenegraph, type_ids::ScenegraphTexture);
    CHECK(k.type == type_ids::ScenegraphTexture && k.group == group_ids::Scenegraph && k.instance == 0xFF52E515u && k.instance_high == 0x676BC824u);
}

TEST_CASE("dxt1 decodes endpoints, interpolation and 1-bit alpha")
{
    // c0 = pure red (0xF800), c1 = pure blue (0x001F); c0 > c1 -> 4-color mode.
    // Indices row 0: 0,1,2,3 ; other rows 0.
    const uint8_t block[8] = {0x00, 0xF8, 0x1F, 0x00, 0b11100100, 0, 0, 0};
    std::vector<uint8_t> rgba;
    CHECK(dxt::decode_dxt1(block, 4, 4, rgba));
    CHECK(rgba.size() == 64);
    CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);     // red
    CHECK(rgba[4] == 0 && rgba[5] == 0 && rgba[6] == 255);                       // blue
    CHECK(rgba[8] == 170 && rgba[10] == 85);                                     // 2/3 red
    CHECK(rgba[12] == 85 && rgba[14] == 170);                                    // 1/3 red

    // c0 <= c1 -> 3-color mode with transparent index 3.
    const uint8_t block2[8] = {0x1F, 0x00, 0x00, 0xF8, 0b00000011, 0, 0, 0};
    CHECK(dxt::decode_dxt1(block2, 4, 4, rgba));
    CHECK(rgba[3] == 0);
    CHECK(!dxt::decode_dxt1(std::span<const uint8_t>(block, 4), 4, 4, rgba));
}

TEST_CASE("dxt5 decodes interpolated alpha")
{
    uint8_t block[16] = {};
    block[0] = 255; // a0
    block[1] = 0;   // a1, a0 > a1 -> 8-step palette
    block[2] = 0b00001000; // pixel0 index 0, pixel1 index 1
    block[8] = 0xFF; block[9] = 0xFF; // white color
    std::vector<uint8_t> rgba;
    CHECK(dxt::decode_dxt5(block, 4, 4, rgba));
    CHECK(rgba[3] == 255);
    CHECK(rgba[7] == 0);
    CHECK(rgba[0] == 255 && rgba[1] == 255 && rgba[2] == 255);
}

TEST_CASE("scenegraph texture parses a v9 DXT1 image")
{
    std::vector<uint8_t> d;
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) d.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    auto str = [&](const char* s) { d.push_back(static_cast<uint8_t>(std::strlen(s))); d.insert(d.end(), s, s + std::strlen(s)); };
    u32(0xFFFF0001); u32(0);                 // mark, no links
    u32(1); u32(type_ids::ScenegraphTexture);  // one block
    str("cImageData"); u32(type_ids::ScenegraphTexture); u32(9);
    str("cSGResource"); u32(0); u32(2); str("test_txtr");
    u32(8); u32(4); u32(4);                  // 8x4 DXT1
    u32(2); u32(0); u32(1); u32(0);          // mips, float, subimages, selected
    str("");                                 // image name
    u32(2);                                  // mip count
    d.push_back(0); u32(8);                  // 4x2 mip (1 block)
    for (int i = 0; i < 8; ++i) d.push_back(0);
    d.push_back(0); u32(16);                 // 8x4 mip (2 blocks): red
    for (int b = 0; b < 2; ++b) { d.push_back(0x00); d.push_back(0xF8); d.push_back(0x00); d.push_back(0xF8); for (int i = 0; i < 4; ++i) d.push_back(0); }
    u32(0xFF00FF00); u32(0);                 // representative color, bump scale

    std::string err;
    auto t = ScenegraphTexture::parse(d, err);
    CHECK(t.has_value());
    if (!t) return;
    CHECK(t->name == "test_txtr");
    CHECK(t->width == 8 && t->height == 4 && t->format == TextureFormat::DXT1 && t->mips.size() == 2);
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    CHECK(t->decode_largest(rgba, w, h, err));
    CHECK(w == 8 && h == 4);
    CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0);

    d.resize(d.size() - 20);
    CHECK(!ScenegraphTexture::parse(d, err));
}

TEST_CASE("scenegraph LIFO mips are resolved and preferred when larger")
{
    auto u32 = [](std::vector<uint8_t>& d, uint32_t v) { for (int i = 0; i < 4; ++i) d.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    auto str = [](std::vector<uint8_t>& d, const char* s) { d.push_back(static_cast<uint8_t>(std::strlen(s))); d.insert(d.end(), s, s + std::strlen(s)); };

    // TXTR 8x8 DXT1: embedded 4x4 mip (1 block, blue) + LIFO reference for the 8x8 mip.
    std::vector<uint8_t> t;
    u32(t, 0xFFFF0001); u32(t, 0); u32(t, 1); u32(t, type_ids::ScenegraphTexture);
    str(t, "cImageData"); u32(t, type_ids::ScenegraphTexture); u32(t, 9);
    str(t, "cSGResource"); u32(t, 0); u32(t, 2); str(t, "x_txtr");
    u32(t, 8); u32(t, 8); u32(t, 4); u32(t, 2); u32(t, 0); u32(t, 1); u32(t, 0); str(t, "");
    u32(t, 2);
    t.push_back(0); u32(t, 8); t.insert(t.end(), {0x1F, 0x00, 0x1F, 0x00, 0, 0, 0, 0});
    t.push_back(1); str(t, "x_lifo");
    u32(t, 0); u32(t, 0);

    // LIFO with the 8x8 mip: 4 red blocks.
    std::vector<uint8_t> l;
    u32(l, 0xFFFF0001); u32(l, 0); u32(l, 1); u32(l, type_ids::ScenegraphLifo);
    str(l, "cLevelInfo"); u32(l, type_ids::ScenegraphLifo); u32(l, 9);
    str(l, "cSGResource"); u32(l, 0); u32(l, 2); str(l, "x_lifo");
    u32(l, 8); u32(l, 8); u32(l, 16); u32(l, 32);
    for (int b = 0; b < 4; ++b) l.insert(l.end(), {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0});

    std::string err;
    auto tex = ScenegraphTexture::parse(t, err);
    CHECK(tex && tex->lifo_names.size() == 2 && tex->lifo_names[1] == "x_lifo");
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    CHECK(tex && tex->decode_largest(rgba, w, h, err));
    CHECK(w == 4 && rgba[2] == 255); // embedded blue 4x4 without a resolver
    std::string asked;
    auto resolver = [&](const std::string& name) -> std::optional<std::vector<uint8_t>> { asked = name; return l; };
    CHECK(tex && tex->decode_largest(rgba, w, h, err, resolver));
    CHECK(asked == "x_lifo");
    CHECK(w == 8 && h == 8 && rgba[0] == 255 && rgba[2] == 0); // red 8x8 from the LIFO
}
