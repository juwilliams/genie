#pragma once

#include "content/resource_key.h"

#include <cstdint>
#include <string_view>

namespace genie {

// Name hashes used to build resource keys from file names
// (input is trimmed and lower-cased first).
uint32_t crc24(std::string_view s);        // OpenPGP CRC-24
uint32_t crc32_mpeg2(std::string_view s);  // CRC-32/MPEG-2

uint32_t instance_hash(std::string_view name);      // 0xFF000000 | crc24
uint32_t instance_high_hash(std::string_view name); // crc32/mpeg2
uint32_t group_hash(std::string_view name);         // 0x7F000000 | crc24

ResourceKey key_from_name(std::string_view name, uint32_t group, uint32_t type);

namespace group_ids {
inline constexpr uint32_t Scenegraph = 0x1C0532FA;
} // namespace group_ids

} // namespace genie
