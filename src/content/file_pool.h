#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace genie {

// Reads byte ranges from files while keeping only a bounded number of OS file
// handles open (least recently used are closed first). An install has
// hundreds of packages, more than the C runtime allows open at once on Windows.
namespace file_pool {

inline constexpr size_t kMaxOpenFiles = 64;

bool read(const std::filesystem::path& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string& error);

// Closes every pooled handle (e.g. before tests delete files).
void close_all();

size_t open_count();

} // namespace file_pool
} // namespace genie
