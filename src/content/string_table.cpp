#include "content/string_table.h"

#include "content/binary_reader.h"

#include <format>

namespace genie {

std::optional<StringTable> StringTable::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    StringTable t;
    t.name = r.fixed_string(64);
    t.format = r.u16();
    const uint16_t count = r.u16();
    if (!r.ok()) {
        error = "STR# header truncated";
        return std::nullopt;
    }
    if (t.format != 0xFFFD) {
        error = std::format("unsupported STR# format 0x{:04X}", t.format);
        return std::nullopt;
    }
    t.entries.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        Entry e;
        e.language = r.u8();
        e.value = r.c_string();
        e.description = r.c_string();
        if (!r.ok()) {
            error = std::format("STR# entry {} of {} truncated", i, count);
            return std::nullopt;
        }
        t.entries.push_back(std::move(e));
    }
    return t;
}

size_t StringTable::count(uint8_t language) const
{
    size_t n = 0;
    for (const auto& e : entries) {
        n += e.language == language;
    }
    return n;
}

std::optional<std::string> StringTable::get(size_t index, uint8_t language) const
{
    for (uint8_t lang : {language, uint8_t{1}}) {
        size_t n = 0;
        for (const auto& e : entries) {
            if (e.language == lang) {
                if (n == index) {
                    return e.value;
                }
                ++n;
            }
        }
    }
    return std::nullopt;
}

} // namespace genie
