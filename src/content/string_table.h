#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

// STR# text list resource: a set of strings, each tagged with a language id.
struct StringTable {
    struct Entry {
        uint8_t language = 0; // 1 = US English
        std::string value;    // UTF-8
        std::string description;
    };

    std::string name;
    uint16_t format = 0;
    std::vector<Entry> entries;

    // Returns the index-th string for `language`, falling back to US English.
    std::optional<std::string> get(size_t index, uint8_t language = 1) const;
    size_t count(uint8_t language = 1) const;

    static std::optional<StringTable> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
