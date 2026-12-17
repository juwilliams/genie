#include "content/refpack.h"

#include <cstring>

namespace genie::refpack {
namespace {

struct Header {
    size_t header_size;
    uint32_t uncompressed_size;
};

std::optional<Header> parse_header(std::span<const uint8_t> d)
{
    if (d.size() < 2 || d[1] != 0xFB) {
        return std::nullopt;
    }
    const uint8_t flags = d[0];
    // Valid flag bytes have the 0x10 bit set; 0x01 adds a compressed-size field,
    // 0x80 widens the size fields from 3 to 4 bytes.
    if ((flags & 0x3E) != 0x10) {
        return std::nullopt;
    }
    const size_t field = (flags & 0x80) ? 4 : 3;
    size_t pos = 2;
    if (flags & 0x01) {
        pos += field;
    }
    if (d.size() < pos + field) {
        return std::nullopt;
    }
    uint32_t size = 0;
    for (size_t i = 0; i < field; ++i) {
        size = (size << 8) | d[pos + i];
    }
    return Header{pos + field, size};
}

} // namespace

bool has_header(std::span<const uint8_t> data) { return parse_header(data).has_value(); }

std::optional<uint32_t> uncompressed_size(std::span<const uint8_t> data)
{
    auto h = parse_header(data);
    if (!h) {
        return std::nullopt;
    }
    return h->uncompressed_size;
}

std::optional<std::vector<uint8_t>> decompress(std::span<const uint8_t> in, std::string& error)
{
    auto header = parse_header(in);
    if (!header) {
        error = "missing RefPack header";
        return std::nullopt;
    }

    std::vector<uint8_t> out(header->uncompressed_size);
    size_t ip = header->header_size;
    size_t op = 0;

    auto fail = [&](const char* msg) -> std::optional<std::vector<uint8_t>> {
        error = msg;
        return std::nullopt;
    };

    while (ip < in.size()) {
        const uint8_t b0 = in[ip];
        size_t literal = 0;
        size_t copy = 0;
        size_t offset = 0;
        bool stop = false;

        if (b0 < 0x80) {
            if (ip + 2 > in.size()) return fail("truncated 2-byte opcode");
            const uint8_t b1 = in[ip + 1];
            literal = b0 & 0x03;
            copy = ((b0 & 0x1C) >> 2) + 3;
            offset = ((static_cast<size_t>(b0) & 0x60) << 3) + b1 + 1;
            ip += 2;
        } else if (b0 < 0xC0) {
            if (ip + 3 > in.size()) return fail("truncated 3-byte opcode");
            const uint8_t b1 = in[ip + 1], b2 = in[ip + 2];
            literal = (b1 >> 6) & 0x03;
            copy = (b0 & 0x3F) + 4;
            offset = ((static_cast<size_t>(b1) & 0x3F) << 8) + b2 + 1;
            ip += 3;
        } else if (b0 < 0xE0) {
            if (ip + 4 > in.size()) return fail("truncated 4-byte opcode");
            const uint8_t b1 = in[ip + 1], b2 = in[ip + 2], b3 = in[ip + 3];
            literal = b0 & 0x03;
            copy = ((static_cast<size_t>(b0) & 0x0C) << 6) + b3 + 5;
            offset = ((static_cast<size_t>(b0) & 0x10) << 12) + (static_cast<size_t>(b1) << 8) + b2 + 1;
            ip += 4;
        } else if (b0 < 0xFC) {
            literal = ((b0 & 0x1F) << 2) + 4;
            ip += 1;
        } else {
            literal = b0 & 0x03;
            ip += 1;
            stop = true;
        }

        if (ip + literal > in.size()) return fail("literal run past end of input");
        if (op + literal > out.size()) return fail("literal run past end of output");
        std::memcpy(out.data() + op, in.data() + ip, literal);
        ip += literal;
        op += literal;

        if (copy) {
            if (offset > op) return fail("back-reference before start of output");
            if (op + copy > out.size()) return fail("copy past end of output");
            // Byte-by-byte: source and destination may overlap (run-length style copies).
            const size_t src = op - offset;
            for (size_t i = 0; i < copy; ++i) {
                out[op + i] = out[src + i];
            }
            op += copy;
        }

        if (stop) {
            break;
        }
    }

    if (op != out.size()) {
        return fail("stream ended before expected size");
    }
    return out;
}

} // namespace genie::refpack
