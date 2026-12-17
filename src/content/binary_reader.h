#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <string>

namespace genie {

// Bounds-checked little-endian reader over a byte span. Reads past the end
// set `ok()` to false and return zero/empty instead of overrunning.
class BinaryReader {
public:
    explicit BinaryReader(std::span<const uint8_t> data) : m_data(data) {}

    bool ok() const { return m_ok; }
    size_t pos() const { return m_pos; }
    size_t size() const { return m_data.size(); }
    size_t remaining() const { return m_pos <= m_data.size() ? m_data.size() - m_pos : 0; }
    void seek(size_t pos) { if (pos > m_data.size()) m_ok = false; else m_pos = pos; }
    void skip(size_t n) { seek(m_pos + n); }

    uint8_t u8() { uint8_t v = 0; read(&v, 1); return v; }
    uint16_t u16() { uint8_t b[2]{}; read(b, 2); return static_cast<uint16_t>(b[0] | (b[1] << 8)); }
    uint32_t u32()
    {
        uint8_t b[4]{};
        read(b, 4);
        return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    float f32() { uint32_t u = u32(); float f; std::memcpy(&f, &u, 4); return f; }

    // Fixed-size field, trimmed at the first NUL.
    std::string fixed_string(size_t n)
    {
        std::string s(n, '\0');
        read(s.data(), n);
        s.resize(std::strlen(s.c_str()));
        return s;
    }
    // String prefixed by a 7-bit variable-length size (scenegraph/.NET style).
    std::string var_string()
    {
        uint32_t len = 0;
        int shift = 0;
        while (m_ok) {
            const uint8_t b = u8();
            len |= static_cast<uint32_t>(b & 0x7F) << shift;
            shift += 7;
            if (!(b & 0x80) || shift > 28) break;
        }
        if (len > remaining()) {
            m_ok = false;
            return {};
        }
        return fixed_string(len);
    }
    // String prefixed by a u32 size.
    std::string str32()
    {
        const uint32_t len = u32();
        if (len > remaining()) {
            m_ok = false;
            return {};
        }
        return fixed_string(len);
    }
    // NUL-terminated string.
    std::string c_string()
    {
        std::string s;
        while (m_ok) {
            if (m_pos >= m_data.size()) { m_ok = false; break; }
            const char c = static_cast<char>(m_data[m_pos++]);
            if (c == '\0') break;
            s.push_back(c);
        }
        return s;
    }

private:
    void read(void* dst, size_t n)
    {
        if (!m_ok || n > remaining()) { m_ok = false; return; }
        std::memcpy(dst, m_data.data() + m_pos, n);
        m_pos += n;
    }

    std::span<const uint8_t> m_data;
    size_t m_pos = 0;
    bool m_ok = true;
};

} // namespace genie
