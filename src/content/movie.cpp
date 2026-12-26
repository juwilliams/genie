#include "content/movie.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>

namespace genie {

namespace {

uint32_t le32(std::span<const uint8_t> d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | static_cast<uint32_t>(d[at + 3]) << 24; }
int le16(std::span<const uint8_t> d, size_t at) { return d[at] | d[at + 1] << 8; }

// The bits of a picture: kept in 16-bit words, read from the top bit down.
// Past the end they read as 0.
class Bits {
public:
    explicit Bits(std::span<const uint8_t> data) : m_data(data) {}
    uint32_t peek(int n)
    {
        while (m_have < n) {
            const uint32_t word = m_at + 1 < m_data.size() ? static_cast<uint32_t>(le16(m_data, m_at)) : 0;
            m_at += 2;
            m_bits = m_bits << 16 | word;
            m_have += 16;
        }
        return static_cast<uint32_t>(m_bits >> (m_have - n)) & ((1u << n) - 1);
    }
    void skip(int n)
    {
        peek(n);
        m_have -= n;
    }
    uint32_t get(int n)
    {
        const uint32_t v = peek(n);
        m_have -= n;
        return v;
    }
    int get_signed(int n)
    {
        const int v = static_cast<int>(get(n));
        return v >= 1 << (n - 1) ? v - (1 << n) : v;
    }
    bool past_end() const { return m_at > m_data.size() + 8; }

private:
    std::span<const uint8_t> m_data;
    size_t m_at = 0;
    uint64_t m_bits = 0;
    int m_have = 0;
};

// The codes for a block's values are MPEG-1's (ISO 11172-2 table B.5c): each
// stands for how many zeros come first and the size of the value after them.
struct Code {
    uint8_t run, level, bits;
};
constexpr uint8_t kEnd = 0, kEscape = 255; // as levels

const std::vector<Code>& codes() // by the next 16 bits
{
    static const std::vector<Code> table = [] {
        struct Raw {
            uint8_t code, bits;
        };
        static constexpr Raw run0[] = {{0x3, 2}, {0x4, 4}, {0x5, 5}, {0x6, 7}, {0x26, 8}, {0x21, 8}, {0xa, 10}, {0x1d, 12}, {0x18, 12}, {0x13, 12},
            {0x10, 12}, {0x1a, 13}, {0x19, 13}, {0x18, 13}, {0x17, 13}, {0x1f, 14}, {0x1e, 14}, {0x1d, 14}, {0x1c, 14}, {0x1b, 14}, {0x1a, 14},
            {0x19, 14}, {0x18, 14}, {0x17, 14}, {0x16, 14}, {0x15, 14}, {0x14, 14}, {0x13, 14}, {0x12, 14}, {0x11, 14}, {0x10, 14}, {0x18, 15},
            {0x17, 15}, {0x16, 15}, {0x15, 15}, {0x14, 15}, {0x13, 15}, {0x12, 15}, {0x11, 15}, {0x10, 15}};
        static constexpr Raw run1[] = {{0x3, 3}, {0x6, 6}, {0x25, 8}, {0xc, 10}, {0x1b, 12}, {0x16, 13}, {0x15, 13}, {0x1f, 15}, {0x1e, 15},
            {0x1d, 15}, {0x1c, 15}, {0x1b, 15}, {0x1a, 15}, {0x19, 15}, {0x13, 16}, {0x12, 16}, {0x11, 16}, {0x10, 16}};
        static constexpr Raw run2[] = {{0x5, 4}, {0x4, 7}, {0xb, 10}, {0x14, 12}, {0x14, 13}};
        static constexpr Raw run3[] = {{0x7, 5}, {0x24, 8}, {0x1c, 12}, {0x13, 13}};
        static constexpr Raw run4[] = {{0x6, 5}, {0xf, 10}, {0x12, 12}};
        static constexpr Raw run5[] = {{0x7, 6}, {0x9, 10}, {0x12, 13}};
        static constexpr Raw run6[] = {{0x5, 6}, {0x1e, 12}, {0x14, 16}};
        static constexpr Raw run7_16[][2] = {{{0x4, 6}, {0x15, 12}}, {{0x7, 7}, {0x11, 12}}, {{0x5, 7}, {0x11, 13}}, {{0x27, 8}, {0x10, 13}},
            {{0x23, 8}, {0x1a, 16}}, {{0x22, 8}, {0x19, 16}}, {{0x20, 8}, {0x18, 16}}, {{0xe, 10}, {0x17, 16}}, {{0xd, 10}, {0x16, 16}},
            {{0x8, 10}, {0x15, 16}}};
        static constexpr Raw run17_31[] = {{0x1f, 12}, {0x1a, 12}, {0x19, 12}, {0x17, 12}, {0x16, 12}, {0x1f, 13}, {0x1e, 13}, {0x1d, 13},
            {0x1c, 13}, {0x1b, 13}, {0x1f, 16}, {0x1e, 16}, {0x1d, 16}, {0x1c, 16}, {0x1b, 16}};
        std::vector<Code> t(1 << 16, Code{0, 0, 0});
        auto put = [&](Raw r, int run, int level) {
            const size_t from = static_cast<size_t>(r.code) << (16 - r.bits), n = size_t{1} << (16 - r.bits);
            for (size_t i = 0; i < n; ++i) t[from + i] = {static_cast<uint8_t>(run), static_cast<uint8_t>(level), r.bits};
        };
        auto all = [&](std::span<const Raw> list, int run) {
            for (size_t i = 0; i < list.size(); ++i) put(list[i], run, static_cast<int>(i) + 1);
        };
        all(run0, 0), all(run1, 1), all(run2, 2), all(run3, 3), all(run4, 4), all(run5, 5), all(run6, 6);
        for (size_t i = 0; i < std::size(run7_16); ++i) all(run7_16[i], static_cast<int>(i) + 7);
        for (size_t i = 0; i < std::size(run17_31); ++i) put(run17_31[i], static_cast<int>(i) + 17, 1);
        put({0x1, 6}, 0, kEscape);
        put({0x2, 2}, 0, kEnd);
        return t;
    }();
    return table;
}

constexpr uint8_t kZigZag[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
constexpr uint8_t kQuant[64] = {8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34,
    37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};
// 4096 over each row's and column's scale in the fast cosine transform below.
constexpr uint16_t kInverseScales[64] = {4096, 2953, 3135, 3483, 4096, 5213, 7568, 14846, 2953, 2129, 2260, 2511, 2953, 3759, 5457, 10703, 3135, 2260,
    2399, 2666, 3135, 3990, 5793, 11363, 3483, 2511, 2666, 2962, 3483, 4433, 6436, 12625, 4096, 2953, 3135, 3483, 4096, 5213, 7568, 14846, 5213,
    3759, 3990, 4433, 5213, 6635, 9633, 18895, 7568, 5457, 5793, 6436, 7568, 9633, 13985, 27432, 14846, 10703, 11363, 12625, 14846, 18895, 27432,
    53809};

// One pass of the inverse cosine transform over 8 values `step` apart.
void transform(const int* in, int* out, size_t step)
{
    constexpr int kRoot = 181, kA4 = 669, kA2 = 277, kA5 = 196;
    const auto s = [&](size_t i) { return in[i * step]; };
    const int a1 = s(1) + s(7), a7 = s(1) - s(7), a5 = s(5) + s(3), a3 = s(5) - s(3);
    const int a2 = s(2) + s(6), a6 = (kRoot * (s(2) - s(6))) >> 8, a0 = s(0) + s(4), a4 = s(0) - s(4);
    const int b0 = (((kA4 - kA5) * a7 - kA5 * a3) >> 9) + a1 + a5;
    const int b1 = (((kA4 - kA5) * a7 - kA5 * a3) >> 9) + ((kRoot * (a1 - a5)) >> 8);
    const int b2 = (((kA2 + kA5) * a3 + kA5 * a7) >> 9) + ((kRoot * (a1 - a5)) >> 8);
    const int b3 = ((kA2 + kA5) * a3 + kA5 * a7) >> 9;
    out[0 * step] = a0 + a2 + a6 + b0;
    out[1 * step] = a4 + a6 + b1;
    out[2 * step] = a4 - a6 + b2;
    out[3 * step] = a0 - a2 - a6 + b3;
    out[4 * step] = a0 - a2 - a6 - b3;
    out[5 * step] = a4 - a6 - b2;
    out[6 * step] = a4 + a6 - b1;
    out[7 * step] = a0 + a2 + a6 - b0;
}

uint8_t byte(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

} // namespace

std::optional<Movie> Movie::parse(std::vector<uint8_t> data, std::string& error)
{
    Movie m;
    m.m_data = std::move(data);
    const std::span<const uint8_t> d(m.m_data);
    std::vector<Chunk> sounds;
    std::span<const uint8_t> sound_header;
    for (size_t at = 0; at + 8 <= d.size();) {
        const size_t size = le32(d, at + 4);
        if (size < 8 || size > d.size() - at) break; // cut short: what there is still plays
        const std::string_view name(reinterpret_cast<const char*>(d.data() + at), 4);
        const Chunk chunk{at + 8, size - 8, name[3]};
        if (name.starts_with("MAD") && chunk.size >= 16) {
            const int w = le16(d, chunk.at + 8), h = le16(d, chunk.at + 10);
            if (m.m_frames.empty()) {
                if (w < 16 || h < 16 || w > 2048 || h > 2048) {
                    error = std::format("a movie {} by {}", w, h);
                    return std::nullopt;
                }
                m.m_width = w, m.m_height = h;
                // How long each picture shows: thousandths of a second, and 65536ths of one.
                const double ms = le16(d, chunk.at + 6) + le16(d, chunk.at + 4) / 65536.0;
                if (ms >= 5 && ms <= 1000) m.m_frame_seconds = ms / 1000;
            }
            if (w == m.m_width && h == m.m_height) m.m_frames.push_back(chunk);
        } else if (name == "SCHl") {
            sound_header = d.subspan(chunk.at, chunk.size);
        } else if (name == "SCDl") {
            sounds.push_back(chunk);
        }
        at += size;
    }
    if (m.m_frames.empty()) {
        error = "not a movie";
        return std::nullopt;
    }
    if (!sounds.empty()) m.read_sound(sounds, sound_header);
    return m;
}

bool Movie::read_sound(const std::vector<Chunk>& chunks, std::span<const uint8_t> header)
{
    // The settings: "PT", which kind of machine it's for, then a tag, a
    // length and a big-endian number each, FF at the end.
    int channels = 1, rate = 22050, revision = 1;
    for (size_t at = 4; at + 2 <= header.size() && header[at] != 0xFF;) {
        const uint8_t tag = header[at++];
        if (tag == 0xFC || tag == 0xFD || tag == 0xFE) continue; // a part begins
        const size_t size = header[at++];
        if (size > 4 || at + size > header.size()) break;
        int value = 0;
        for (size_t i = 0; i < size; ++i) value = value << 8 | header[at + i];
        at += size;
        if (tag == 0x80) revision = value;
        else if (tag == 0x82) channels = value;
        else if (tag == 0x84) rate = value;
    }
    if (channels < 1 || channels > 2 || rate < 4000 || rate > 96000 || revision < 1 || revision > 2) return false;
    m_sound.channels = channels, m_sound.rate = rate;
    const auto n = static_cast<size_t>(channels);
    int now[2] = {0, 0}, before[2] = {0, 0};
    // Each piece: its number of samples, where each channel's begin (after
    // these numbers), then blocks as in Maxis XA sounds, 28 samples in 15
    // bytes, but each channel's together.
    static constexpr int kCoefficients[4][2] = {{0, 0}, {240, 0}, {460, -208}, {392, -220}};
    for (const Chunk& c : chunks) {
        const std::span<const uint8_t> d(m_data.data() + c.at, c.size);
        if (d.size() < 4 + 4 * n) continue;
        const size_t count = std::min<size_t>(le32(d, 0), d.size() * 2);
        const size_t start = m_sound.samples.size();
        m_sound.samples.resize(start + count * n);
        for (size_t ch = 0; ch < n; ++ch) {
            size_t at = 4 + 4 * n + le32(d, 4 + 4 * ch);
            if (revision == 1 && at + 4 <= d.size()) {
                now[ch] = static_cast<int16_t>(le16(d, at));
                before[ch] = static_cast<int16_t>(le16(d, at + 2));
                at += 4;
            }
            for (size_t done = 0; done < count && at + 15 <= d.size(); at += 15) {
                const auto& k = kCoefficients[d[at] >> 4 & 3];
                const int shift = 20 - (d[at] & 0x0F);
                for (size_t i = 0; i < 28 && done < count; ++i, ++done) {
                    int v = d[at + 1 + i / 2] >> (i % 2 ? 0 : 4) & 0x0F;
                    if (v & 8) v -= 16;
                    const int s = std::clamp((v * (1 << shift) + now[ch] * k[0] + before[ch] * k[1]) >> 8, -32768, 32767);
                    before[ch] = now[ch];
                    now[ch] = s;
                    m_sound.samples[start + done * n + ch] = static_cast<int16_t>(s);
                }
            }
        }
    }
    return true;
}

bool Movie::next()
{
    if (m_at >= m_frames.size()) return false;
    const Chunk& c = m_frames[m_at++];
    const bool from_last = c.kind != 'k' && !m_last.planes[0].empty();
    decode_picture({m_data.data() + c.at, c.size}, from_last);
    if (c.kind != 'e') m_last = m_now;
    return true;
}

bool Movie::decode_picture(std::span<const uint8_t> data, bool from_last)
{
    const int columns = (m_width + 15) / 16, rows = (m_height + 15) / 16;
    const int stride[3] = {columns * 16, columns * 8, columns * 8};
    const int height[3] = {rows * 16, rows * 8, rows * 8};
    for (size_t p = 0; p < 3; ++p) m_now.planes[p].resize(static_cast<size_t>(stride[p]) * static_cast<size_t>(height[p]));

    const int scale = data[13];
    int quant[64];
    quant[0] = kInverseScales[0] * kQuant[0] >> 11;
    for (size_t i = 1; i < 64; ++i) quant[i] = (kInverseScales[i] * kQuant[i] * scale + 32) >> 10;

    Bits bits(data.subspan(16));
    const auto& table = codes();
    const auto motion = [&bits]() -> int {
        if (!bits.get(1)) return 0;
        const int base = bits.get(1) ? -17 : 0;
        return base + static_cast<int>(bits.get(4)) + 1;
    };
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            // Which of the six blocks (four of brightness, one for each
            // color) are copied from the last picture, and from how far off.
            uint32_t copied = 0;
            int dx = 0, dy = 0;
            if (from_last) {
                const bool first = bits.get(1);
                if (first || bits.get(1)) {
                    copied = first ? 63 : bits.get(6);
                    dx = motion();
                    dy = motion();
                }
            }
            for (int b = 0; b < 6; ++b) {
                const size_t p = b < 4 ? 0 : static_cast<size_t>(b - 3);
                const int s = stride[p];
                const int x = b < 4 ? column * 16 + (b & 1) * 8 : column * 8, y = b < 4 ? row * 16 + (b & 2) * 4 : row * 8;
                uint8_t* out = m_now.planes[p].data() + y * s + x;
                if (copied >> b & 1) {
                    const int lighter = 2 * motion();
                    const int from = (y + (b < 4 ? dy : dy / 2)) * s + x + (b < 4 ? dx : dx / 2);
                    if (from < 0 || from + 7 * s + 8 > s * height[p]) continue;
                    const uint8_t* in = m_last.planes[p].data() + from;
                    for (int j = 0; j < 8; ++j) {
                        for (int i = 0; i < 8; ++i) out[j * s + i] = byte(in[j * s + i] + lighter);
                    }
                    continue;
                }
                int block[64] = {};
                block[0] = (128 + bits.get_signed(8)) * quant[0];
                for (int i = 0;;) {
                    const Code code = table[bits.peek(16)];
                    if (code.bits == 0) return false;
                    bits.skip(code.bits);
                    if (code.level == kEnd) break;
                    int level;
                    bool minus;
                    if (code.level == kEscape) {
                        level = bits.get_signed(10);
                        i += static_cast<int>(bits.get(6)) + 1;
                        minus = level < 0;
                        level = std::abs(level);
                    } else {
                        level = code.level;
                        i += code.run + 1;
                        minus = bits.get(1);
                    }
                    if (i > 63 || bits.past_end()) return false;
                    const size_t at = kZigZag[i];
                    level = (((level * quant[at]) >> 4) - 1) | 1;
                    block[at] = minus ? -level : level;
                }
                block[0] += 4;
                int half[64], whole[64];
                for (size_t i = 0; i < 8; ++i) transform(block + i, half + i, 8);
                for (size_t j = 0; j < 8; ++j) transform(half + j * 8, whole + j * 8, 1);
                for (int j = 0; j < 8; ++j) {
                    for (int i = 0; i < 8; ++i) out[j * s + i] = byte(whole[j * 8 + i] >> 4);
                }
            }
        }
    }
    return true;
}

void Movie::rgba(std::vector<uint8_t>& out) const
{
    out.resize(static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4);
    if (m_now.planes[0].empty()) {
        std::fill(out.begin(), out.end(), uint8_t{0});
        return;
    }
    const int stride = (m_width + 15) / 16 * 16;
    uint8_t* o = out.data();
    for (int y = 0; y < m_height; ++y) {
        for (int x = 0; x < m_width; ++x, o += 4) {
            const int l = (m_now.planes[0][static_cast<size_t>(y * stride + x)] - 16) * 298;
            const size_t c = static_cast<size_t>(y / 2 * (stride / 2) + x / 2);
            const int u = m_now.planes[1][c] - 128, v = m_now.planes[2][c] - 128;
            o[0] = byte((l + 409 * v + 128) >> 8);
            o[1] = byte((l - 100 * u - 208 * v + 128) >> 8);
            o[2] = byte((l + 516 * u + 128) >> 8);
            o[3] = 255;
        }
    }
}

} // namespace genie
