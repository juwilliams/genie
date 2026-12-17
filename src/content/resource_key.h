#pragma once

#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>

namespace genie {

// Type/Group/Instance(/InstanceHigh) identifier for a resource in a DBPF package.
struct ResourceKey {
    uint32_t type = 0;
    uint32_t group = 0;
    uint32_t instance = 0;
    uint32_t instance_high = 0;

    friend bool operator==(const ResourceKey&, const ResourceKey&) = default;
};

struct ResourceKeyHash {
    size_t operator()(const ResourceKey& k) const noexcept
    {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t v : {k.type, k.group, k.instance, k.instance_high}) {
            h ^= v;
            h *= 1099511628211ull;
        }
        return static_cast<size_t>(h);
    }
};

// Well-known resource type ids.
namespace type_ids {
inline constexpr uint32_t Directory = 0xE86B1EEF; // DIR: compressed-entry list
inline constexpr uint32_t TextList = 0x53545223;  // STR#
inline constexpr uint32_t UIScript = 0x00000000;  // UI layout scripts
inline constexpr uint32_t Image = 0x856DDBAC;     // raw JPG/PNG/TGA/BMP image
} // namespace type_ids

} // namespace genie

template <>
struct std::formatter<genie::ResourceKey> : std::formatter<std::string_view> {
    auto format(const genie::ResourceKey& k, std::format_context& ctx) const
    {
        return std::format_to(ctx.out(), "{:08X}-{:08X}-{:08X}-{:08X}", k.type, k.group, k.instance_high, k.instance);
    }
};
