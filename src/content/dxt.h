#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace genie::dxt {

// Decode S3TC blocks to RGBA8 (top-down). Returns false if `data` is too short.
bool decode_dxt1(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba);
bool decode_dxt3(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba);
bool decode_dxt5(std::span<const uint8_t> data, int width, int height, std::vector<uint8_t>& rgba);

size_t dxt_size(int width, int height, int block_bytes);

} // namespace genie::dxt
