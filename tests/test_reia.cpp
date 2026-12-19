#include "test_framework.h"

#include "content/reia.h"

#include <cstring>
#include <string>
#include <vector>

using namespace genie;

namespace {

void push32(std::vector<uint8_t>& v, uint32_t x)
{
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

void chunk(std::vector<uint8_t>& v, const char* tag, const std::vector<uint8_t>& data)
{
    v.insert(v.end(), tag, tag + 4);
    push32(v, static_cast<uint32_t>(data.size()));
    v.insert(v.end(), data.begin(), data.end());
    if (data.size() & 1) v.push_back(0);
}

// A 40x20 video (2x1 blocks, the second cut at the edge) with two frames.
std::vector<uint8_t> sample()
{
    std::vector<uint8_t> head;
    for (uint32_t x : {1u, 40u, 20u, 10u, 1u, 2u}) push32(head, x);
    // Frame 1: block 1 all one colour (B=1, G=2, R=3): 1024 pixels as 8 runs of 128.
    std::vector<uint8_t> f1{1};
    for (int i = 0; i < 8; ++i) f1.insert(f1.end(), {static_cast<uint8_t>(-127), 1, 2, 3});
    // Block 2: the first pixel on its own (B=9, G=8, R=7), then 1023 of (0, 0, 0).
    f1.insert(f1.end(), {1, 0, 9, 8, 7});
    int left = 1023;
    while (left > 0) {
        const int run = left > 128 ? 128 : left;
        f1.insert(f1.end(), {static_cast<uint8_t>(1 - run), 0, 0, 0});
        left -= run;
    }
    // Frame 2: block 1 kept; block 2 adds (B+1, G+0, R+255) to every pixel.
    std::vector<uint8_t> f2{0, 1};
    for (int i = 0; i < 8; ++i) f2.insert(f2.end(), {static_cast<uint8_t>(-127), 1, 0, 255});
    std::vector<uint8_t> body;
    body.insert(body.end(), {'R', 'e', 'i', 'a'});
    chunk(body, "head", head);
    chunk(body, "frme", f1);
    chunk(body, "frme", f2);
    std::vector<uint8_t> file{'R', 'I', 'F', 'F'};
    push32(file, static_cast<uint32_t>(body.size()));
    file.insert(file.end(), body.begin(), body.end());
    return file;
}

const uint8_t* pixel(const ReiaVideo& v, int x, int y) { return v.rgba().data() + (y * v.width() + x) * 4; }

} // namespace

TEST_CASE("reia preview videos decode their blocks, runs and frame-to-frame changes")
{
    ReiaVideo v;
    std::string error;
    CHECK(v.open(sample(), error));
    CHECK(v.width() == 40);
    CHECK(v.height() == 20);
    CHECK(v.fps() == 10.0);
    CHECK(v.frame_count() == 2);
    // Frame 1, stored B, G, R.
    CHECK(pixel(v, 5, 5)[0] == 3 && pixel(v, 5, 5)[1] == 2 && pixel(v, 5, 5)[2] == 1 && pixel(v, 5, 5)[3] == 255);
    CHECK(pixel(v, 32, 0)[0] == 7 && pixel(v, 32, 0)[1] == 8 && pixel(v, 32, 0)[2] == 9);
    CHECK(pixel(v, 39, 19)[0] == 0);
    // Frame 2 keeps block 1 and adds to block 2, wrapping at 256.
    CHECK(v.advance(error));
    CHECK(v.frame_index() == 1);
    CHECK(pixel(v, 5, 5)[0] == 3);
    CHECK(pixel(v, 32, 0)[0] == 6 && pixel(v, 32, 0)[1] == 8 && pixel(v, 32, 0)[2] == 10);
    // After the last frame it starts over.
    CHECK(v.advance(error));
    CHECK(v.frame_index() == 0);
    CHECK(pixel(v, 32, 0)[0] == 7);
}

TEST_CASE("reia rejects files that aren't previews")
{
    ReiaVideo v;
    std::string error;
    CHECK(!v.open({'R', 'I', 'F', 'F', 0, 0, 0, 0}, error));
    CHECK(!error.empty());
}
