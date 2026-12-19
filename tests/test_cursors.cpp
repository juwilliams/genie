// The cursor file reader, on small .cur and .ani files built here byte by byte.
#include "test_framework.h"

#include "app/cursors.h"
#include "content/cursor_file.h"

#include <cstring>
#include <string>
#include <vector>

using namespace genie;

namespace {

void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x & 0xFF); v.push_back(x >> 8); }
void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back((x >> (8 * i)) & 0xFF); }

// A 32x32 1-bit cursor: the top-left pixel white, its right neighbour see-through,
// everything else black; hot spot (hx, hy).
std::vector<uint8_t> one_bit_cur(uint16_t hx, uint16_t hy)
{
    std::vector<uint8_t> dib;
    put32(dib, 40); put32(dib, 32); put32(dib, 64); put16(dib, 1); put16(dib, 1);
    put32(dib, 0); put32(dib, 0); put32(dib, 0); put32(dib, 0); put32(dib, 2); put32(dib, 0);
    put32(dib, 0x00000000); put32(dib, 0x00FFFFFF); // palette: black, white
    std::vector<uint8_t> color(32 * 4, 0), mask(32 * 4, 0);
    color[31 * 4] = 0x80;  // bottom-up: the last row stored is the top
    mask[31 * 4] = 0x40;   // the second pixel of the top row is see-through
    dib.insert(dib.end(), color.begin(), color.end());
    dib.insert(dib.end(), mask.begin(), mask.end());
    std::vector<uint8_t> f;
    put16(f, 0); put16(f, 2); put16(f, 1);
    f.push_back(32); f.push_back(32); f.push_back(0); f.push_back(0);
    put16(f, hx); put16(f, hy); put32(f, static_cast<uint32_t>(dib.size())); put32(f, 22);
    f.insert(f.end(), dib.begin(), dib.end());
    return f;
}

void chunk(std::vector<uint8_t>& v, const char* id, const std::vector<uint8_t>& body)
{
    v.insert(v.end(), id, id + 4);
    put32(v, static_cast<uint32_t>(body.size()));
    v.insert(v.end(), body.begin(), body.end());
    if (body.size() & 1) v.push_back(0);
}

} // namespace

TEST_CASE("cursor: 1-bit .cur with mask and hot spot")
{
    std::string error;
    auto f = decode_cur(one_bit_cur(5, 7), error);
    CHECK(f.has_value());
    if (!f) return;
    CHECK(f->width == 32 && f->height == 32);
    CHECK(f->hot_x == 5 && f->hot_y == 7);
    CHECK(f->rgba[0] == 255 && f->rgba[3] == 255); // white, solid
    CHECK(f->rgba[7] == 0);                        // see-through
    CHECK(f->rgba[8] == 0 && f->rgba[11] == 255);  // black, solid
}

TEST_CASE("cursor: .ani steps follow seq and rate")
{
    std::vector<uint8_t> anih;
    put32(anih, 36); put32(anih, 2); put32(anih, 3); put32(anih, 0); put32(anih, 0);
    put32(anih, 0); put32(anih, 0); put32(anih, 6); put32(anih, 3);
    std::vector<uint8_t> rate, seq;
    put32(rate, 60); put32(rate, 30); put32(rate, 6);
    put32(seq, 1); put32(seq, 0); put32(seq, 1);
    std::vector<uint8_t> fram{'f', 'r', 'a', 'm'};
    chunk(fram, "icon", one_bit_cur(1, 1));
    chunk(fram, "icon", one_bit_cur(2, 2));
    std::vector<uint8_t> body{'A', 'C', 'O', 'N'};
    chunk(body, "anih", anih);
    chunk(body, "rate", rate);
    chunk(body, "seq ", seq);
    chunk(body, "LIST", fram);
    std::vector<uint8_t> file{'R', 'I', 'F', 'F'};
    put32(file, static_cast<uint32_t>(body.size()));
    file.insert(file.end(), body.begin(), body.end());

    std::string error;
    auto img = decode_cursor(file, error);
    CHECK(img.has_value());
    if (!img) return;
    CHECK(img->frames.size() == 2);
    CHECK(img->steps.size() == 3);
    CHECK(img->animated());
    CHECK(img->steps[0].frame == 1 && img->steps[1].frame == 0);
    CHECK(img->steps[0].seconds > 0.99 && img->steps[0].seconds < 1.01);
    CHECK(img->frames[1].hot_x == 2);
}

TEST_CASE("cursor: garbage is refused")
{
    std::string error;
    const std::vector<uint8_t> junk{1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(!decode_cursor(junk, error).has_value());
    CHECK(!error.empty());
}

TEST_CASE("cursor: every kind names a file")
{
    for (size_t k = 0; k < kCursorKindCount; ++k) CHECK(!cursor_file_names(static_cast<CursorKind>(k)).empty());
}
