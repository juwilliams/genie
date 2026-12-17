#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie::refpack {

// True if `data` begins with a RefPack (QFS) header, e.g. 10 FB xx xx xx.
bool has_header(std::span<const uint8_t> data);

// Reads the uncompressed size from a RefPack header. Returns nullopt if not RefPack.
std::optional<uint32_t> uncompressed_size(std::span<const uint8_t> data);

// Decompresses a RefPack stream that starts with its header.
// Returns nullopt (and sets `error`) on malformed input; never reads or writes out of bounds.
std::optional<std::vector<uint8_t>> decompress(std::span<const uint8_t> data, std::string& error);

} // namespace genie::refpack
