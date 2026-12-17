#include "content/property_set.h"

#include "content/binary_reader.h"

#include <cctype>
#include <charconv>
#include <format>

namespace genie {
namespace {

constexpr uint32_t kCpfMagic = 0xCBE750E0;
constexpr uint32_t kCpfUint = 0xEB61E4F7;
constexpr uint32_t kCpfUint2 = 0x0C264712;
constexpr uint32_t kCpfString = 0x0B8BEA18;
constexpr uint32_t kCpfFloat = 0xABC78708;
constexpr uint32_t kCpfBool = 0xCBA908E1;

std::string unescape(std::string_view s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const auto end = s.find(';', i);
            if (end != std::string_view::npos) {
                const std::string_view ent = s.substr(i + 1, end - i - 1);
                char c = 0;
                if (ent == "amp") c = '&';
                else if (ent == "lt") c = '<';
                else if (ent == "gt") c = '>';
                else if (ent == "quot") c = '"';
                else if (ent == "apos") c = '\'';
                if (c) {
                    out.push_back(c);
                    i = end;
                    continue;
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

} // namespace

std::optional<PropertySet> PropertySet::parse(std::span<const uint8_t> data, std::string& error)
{
    PropertySet set;
    BinaryReader r(data);
    if (data.size() >= 4 && r.u32() == kCpfMagic) {
        r.u16(); // version
        const uint32_t count = r.u32();
        for (uint32_t i = 0; i < count && r.ok(); ++i) {
            const uint32_t type = r.u32();
            std::string key = r.str32();
            std::string value;
            switch (type) {
            case kCpfUint:
            case kCpfUint2: value = std::to_string(r.u32()); break;
            case kCpfString: value = r.str32(); break;
            case kCpfFloat: value = std::format("{}", r.f32()); break;
            case kCpfBool: value = r.u8() ? "1" : "0"; break;
            default:
                error = std::format("unknown property type 0x{:08X}", type);
                return std::nullopt;
            }
            set.m_values.emplace_back(std::move(key), std::move(value));
        }
        if (!r.ok()) {
            error = "property set truncated";
            return std::nullopt;
        }
        return set;
    }

    const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
    if (text.find("cGZPropertySetString") == std::string_view::npos) {
        error = "not a property set";
        return std::nullopt;
    }
    size_t pos = 0;
    while ((pos = text.find("key=\"", pos)) != std::string_view::npos) {
        pos += 5;
        const auto key_end = text.find('"', pos);
        if (key_end == std::string_view::npos) break;
        const auto open_end = text.find('>', key_end);
        if (open_end == std::string_view::npos) break;
        std::string key(text.substr(pos, key_end - pos));
        std::string value;
        if (text[open_end - 1] != '/') {
            const auto close = text.find('<', open_end + 1);
            if (close == std::string_view::npos) break;
            value = unescape(text.substr(open_end + 1, close - open_end - 1));
            pos = close;
        } else {
            pos = open_end;
        }
        set.m_values.emplace_back(std::move(key), std::move(value));
    }
    return set;
}

const std::string* PropertySet::get(std::string_view key) const
{
    for (const auto& [k, v] : m_values) {
        if (k.size() != key.size()) continue;
        bool same = true;
        for (size_t i = 0; i < k.size() && same; ++i) {
            same = std::tolower(static_cast<unsigned char>(k[i])) == std::tolower(static_cast<unsigned char>(key[i]));
        }
        if (same) return &v;
    }
    return nullptr;
}

std::optional<uint32_t> PropertySet::get_u32(std::string_view key) const
{
    const std::string* s = get(key);
    if (!s) return std::nullopt;
    std::string_view v = *s;
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    int base = 10;
    if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
        v.remove_prefix(2);
        base = 16;
    }
    bool negative = false;
    if (base == 10 && !v.empty() && v.front() == '-') {
        negative = true;
        v.remove_prefix(1);
    }
    uint64_t out = 0;
    const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out, base);
    if (ec != std::errc{} || p != v.data() + v.size()) return std::nullopt;
    return static_cast<uint32_t>(negative ? (0 - out) : out);
}

} // namespace genie
