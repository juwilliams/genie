#pragma once

#include "content/resource_key.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

struct DbpfEntry {
    ResourceKey key;
    uint32_t offset = 0;
    uint32_t stored_size = 0;       // bytes on disk
    uint32_t uncompressed_size = 0; // from the DIR record; 0 if not compressed
    bool compressed = false;
};

// Read-only DBPF package (The Sims 2 uses DBPF 1.0/1.1 with index 7.0/7.1).
// Opens the file, reads the header and index, and reads resource data on demand.
class DbpfPackage {
public:
    static std::optional<DbpfPackage> open(const std::filesystem::path& path, std::string& error);

    DbpfPackage(DbpfPackage&& other) noexcept;
    DbpfPackage& operator=(DbpfPackage&&) = delete;
    DbpfPackage(const DbpfPackage&) = delete;

    const std::filesystem::path& path() const { return m_path; }
    uint32_t major_version() const { return m_major; }
    uint32_t minor_version() const { return m_minor; }
    uint32_t index_minor_version() const { return m_index_minor; }
    const std::vector<DbpfEntry>& entries() const { return m_entries; }

    const DbpfEntry* find(const ResourceKey& key) const;

    // Reads (and decompresses if needed) the resource data.
    std::optional<std::vector<uint8_t>> read(const DbpfEntry& entry, std::string& error) const;
    std::optional<std::vector<uint8_t>> read_raw(const DbpfEntry& entry, std::string& error) const;

    // Parses a package that is already fully in memory. Used by tests.
    static std::optional<DbpfPackage> from_memory(std::vector<uint8_t> bytes, std::string& error);

private:
    DbpfPackage() = default;
    bool parse(std::string& error);
    bool read_bytes(uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string& error) const;

    std::filesystem::path m_path;
    std::vector<uint8_t> m_memory; // non-empty when loaded from memory
    uint64_t m_file_size = 0;

    uint32_t m_major = 0;
    uint32_t m_minor = 0;
    uint32_t m_index_minor = 0;
    std::vector<DbpfEntry> m_entries;
    std::unordered_map<ResourceKey, size_t, ResourceKeyHash> m_lookup;
};

} // namespace genie
