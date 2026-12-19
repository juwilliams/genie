#include "content/reia.h"

#include <cstring>
#include <format>

namespace genie {
namespace {

uint32_t u32(const std::vector<uint8_t>& b, size_t at)
{
    return static_cast<uint32_t>(b[at]) | static_cast<uint32_t>(b[at + 1]) << 8 | static_cast<uint32_t>(b[at + 2]) << 16 |
           static_cast<uint32_t>(b[at + 3]) << 24;
}

constexpr int kBlock = 32;

} // namespace

bool ReiaVideo::open(std::vector<uint8_t> bytes, std::string& error)
{
    m_bytes = std::move(bytes);
    m_frames.clear();
    const auto& b = m_bytes;
    if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "Reiahead", 8) != 0) {
        error = "not a .reia file";
        return false;
    }
    const uint32_t head = u32(b, 16);
    if (head < 24 || 20 + static_cast<size_t>(head) > b.size()) {
        error = "bad .reia header";
        return false;
    }
    const uint32_t w = u32(b, 24), h = u32(b, 28), num = u32(b, 32), den = u32(b, 36), count = u32(b, 40);
    if (w == 0 || h == 0 || w > 4096 || h > 4096) {
        error = std::format("bad .reia size {}x{}", w, h);
        return false;
    }
    m_width = static_cast<int>(w);
    m_height = static_cast<int>(h);
    m_fps = num > 0 && den > 0 ? static_cast<double>(num) / den : 10.0;

    size_t at = 20 + head + (head & 1);
    while (at + 8 <= b.size() && m_frames.size() < count) {
        if (std::memcmp(b.data() + at, "frme", 4) != 0) break;
        const size_t size = u32(b, at + 4);
        if (at + 8 + size > b.size()) break;
        m_frames.emplace_back(b.data() + at + 8, size);
        at += 8 + size + (size & 1); // chunks are padded to an even size
    }
    if (m_frames.empty()) {
        error = "no frames in .reia file";
        return false;
    }
    m_rgba.assign(static_cast<size_t>(m_width) * m_height * 4, 255);
    m_index = 0;
    return decode(0, error);
}

bool ReiaVideo::advance(std::string& error)
{
    if (m_frames.empty()) return false;
    m_index = (m_index + 1) % m_frames.size();
    // The first frame is whole; the rest build on the one before.
    return decode(m_index, error);
}

bool ReiaVideo::decode(size_t index, std::string& error)
{
    const std::span<const uint8_t> f = m_frames[index];
    const bool delta = index > 0;
    size_t at = 0;
    const int bw = (m_width + kBlock - 1) / kBlock, bh = (m_height + kBlock - 1) / kBlock;
    uint8_t block[kBlock * kBlock * 3];
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            if (at >= f.size()) {
                error = std::format("frame {} ends early", index);
                return false;
            }
            if (f[at++] == 0) {
                if (!delta) {
                    error = "first frame keeps a block from no frame";
                    return false;
                }
                continue; // unchanged since the last frame
            }
            // The block's pixels, run-length coded.
            for (int i = 0; i < kBlock * kBlock;) {
                if (at >= f.size()) {
                    error = std::format("frame {} ends inside a block", index);
                    return false;
                }
                const int n = static_cast<int8_t>(f[at++]);
                const int run = n < 0 ? 1 - n : n + 1;
                const bool repeat = n < 0;
                if (at + (repeat ? 3 : static_cast<size_t>(run) * 3) > f.size() || i + run > kBlock * kBlock) {
                    error = std::format("frame {} has a bad run", index);
                    return false;
                }
                for (int k = 0; k < run; ++k, ++i) {
                    const uint8_t* p = f.data() + at + (repeat ? 0 : k * 3);
                    std::memcpy(block + i * 3, p, 3);
                }
                at += repeat ? 3 : static_cast<size_t>(run) * 3;
            }
            // Into the picture (blocks past the edge are cut), B, G, R to RGBA.
            for (int y = 0; y < kBlock; ++y) {
                const int py = by * kBlock + y;
                if (py >= m_height) break;
                for (int x = 0; x < kBlock; ++x) {
                    const int px = bx * kBlock + x;
                    if (px >= m_width) break;
                    uint8_t* out = m_rgba.data() + (static_cast<size_t>(py) * m_width + px) * 4;
                    const uint8_t* in = block + (y * kBlock + x) * 3;
                    if (delta) {
                        out[0] = static_cast<uint8_t>(out[0] + in[2]);
                        out[1] = static_cast<uint8_t>(out[1] + in[1]);
                        out[2] = static_cast<uint8_t>(out[2] + in[0]);
                    } else {
                        out[0] = in[2];
                        out[1] = in[1];
                        out[2] = in[0];
                    }
                }
            }
        }
    }
    return true;
}

} // namespace genie
