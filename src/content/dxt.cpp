#include "content/dxt.h"

#include <algorithm>

namespace genie::dxt {
namespace {

struct RGBA {
    uint8_t r, g, b, a;
};

RGBA from565(uint16_t c)
{
    const uint8_t r = static_cast<uint8_t>((c >> 11) & 0x1F), g = static_cast<uint8_t>((c >> 5) & 0x3F), b = static_cast<uint8_t>(c & 0x1F);
    return {static_cast<uint8_t>((r << 3) | (r >> 2)), static_cast<uint8_t>((g << 2) | (g >> 4)), static_cast<uint8_t>((b << 3) | (b >> 2)), 255};
}

uint8_t mix(uint8_t a, uint8_t b, int wa, int wb, int div) { return static_cast<uint8_t>((a * wa + b * wb) / div); }

// Decodes the 8-byte color part of a block into a 4x4 palette-index image.
void color_block(const uint8_t* p, bool allow_1bit_alpha, RGBA out[16])
{
    const uint16_t c0 = static_cast<uint16_t>(p[0] | (p[1] << 8));
    const uint16_t c1 = static_cast<uint16_t>(p[2] | (p[3] << 8));
    RGBA pal[4];
    pal[0] = from565(c0);
    pal[1] = from565(c1);
    if (c0 > c1 || !allow_1bit_alpha) {
        pal[2] = {mix(pal[0].r, pal[1].r, 2, 1, 3), mix(pal[0].g, pal[1].g, 2, 1, 3), mix(pal[0].b, pal[1].b, 2, 1, 3), 255};
        pal[3] = {mix(pal[0].r, pal[1].r, 1, 2, 3), mix(pal[0].g, pal[1].g, 1, 2, 3), mix(pal[0].b, pal[1].b, 1, 2, 3), 255};
    } else {
        pal[2] = {mix(pal[0].r, pal[1].r, 1, 1, 2), mix(pal[0].g, pal[1].g, 1, 1, 2), mix(pal[0].b, pal[1].b, 1, 1, 2), 255};
        pal[3] = {0, 0, 0, 0};
    }
    const uint32_t bits = static_cast<uint32_t>(p[4]) | (static_cast<uint32_t>(p[5]) << 8) | (static_cast<uint32_t>(p[6]) << 16) | (static_cast<uint32_t>(p[7]) << 24);
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (2 * i)) & 3];
}

void store(const RGBA px[16], int bx, int by, int width, int height, std::vector<uint8_t>& rgba)
{
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const int ix = bx * 4 + x, iy = by * 4 + y;
            if (ix >= width || iy >= height) continue;
            uint8_t* d = &rgba[(static_cast<size_t>(iy) * width + ix) * 4];
            const RGBA& c = px[y * 4 + x];
            d[0] = c.r; d[1] = c.g; d[2] = c.b; d[3] = c.a;
        }
    }
}

template <typename F>
bool decode(std::span<const uint8_t> data, int width, int height, int block_bytes, std::vector<uint8_t>& rgba, F block)
{
    if (width <= 0 || height <= 0) return false;
    const int bw = (width + 3) / 4, bh = (height + 3) / 4;
    if (data.size() < static_cast<size_t>(bw) * bh * block_bytes) return false;
    rgba.assign(static_cast<size_t>(width) * height * 4, 0);
    RGBA px[16];
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            block(&data[(static_cast<size_t>(by) * bw + bx) * block_bytes], px);
            store(px, bx, by, width, height, rgba);
        }
    }
    return true;
}

} // namespace

size_t dxt_size(int width, int height, int block_bytes)
{
    return static_cast<size_t>(std::max(1, (width + 3) / 4)) * std::max(1, (height + 3) / 4) * block_bytes;
}

bool decode_dxt1(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba)
{
    return decode(data, width, height, 8, rgba, [](const uint8_t* p, RGBA px[16]) { color_block(p, true, px); });
}

bool decode_dxt3(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba)
{
    return decode(data, width, height, 16, rgba, [](const uint8_t* p, RGBA px[16]) {
        color_block(p + 8, false, px);
        for (int i = 0; i < 16; ++i) {
            const uint8_t nib = (p[i / 2] >> ((i & 1) * 4)) & 0x0F;
            px[i].a = static_cast<uint8_t>(nib | (nib << 4));
        }
    });
}

bool decode_dxt5(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba)
{
    return decode(data, width, height, 16, rgba, [](const uint8_t* p, RGBA px[16]) {
        color_block(p + 8, false, px);
        const uint8_t a0 = p[0], a1 = p[1];
        uint8_t pal[8] = {a0, a1};
        if (a0 > a1) {
            for (int i = 1; i < 7; ++i) pal[i + 1] = static_cast<uint8_t>(((7 - i) * a0 + i * a1) / 7);
        } else {
            for (int i = 1; i < 5; ++i) pal[i + 1] = static_cast<uint8_t>(((5 - i) * a0 + i * a1) / 5);
            pal[6] = 0;
            pal[7] = 255;
        }
        uint64_t bits = 0;
        for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(p[2 + i]) << (8 * i);
        for (int i = 0; i < 16; ++i) px[i].a = pal[(bits >> (3 * i)) & 7];
    });
}

} // namespace genie::dxt
