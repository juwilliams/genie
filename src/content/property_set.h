#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace genie {

// A game property set ("cGZPropertySetString"): named string/number values,
// stored either as XML or as the binary CPF form.
class PropertySet {
public:
    static std::optional<PropertySet> parse(std::span<const uint8_t> data, std::string& error);

    const std::string* get(std::string_view key) const;
    // Parses decimal or 0x-prefixed hex.
    std::optional<uint32_t> get_u32(std::string_view key) const;

    const std::vector<std::pair<std::string, std::string>>& values() const { return m_values; }

private:
    std::vector<std::pair<std::string, std::string>> m_values;
};

} // namespace genie
