#pragma once

#include "content/dbpf.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

// Indexes every resource across a set of packages. When two packages contain
// the same key, the one added later wins, so add base game first, then
// expansions, then user content.
class ResourceIndex {
public:
    struct Location {
        const DbpfPackage* package = nullptr;
        const DbpfEntry* entry = nullptr;
    };

    struct Stats {
        size_t packages = 0;
        size_t failed_packages = 0;
        size_t resources = 0;
        size_t unique_keys = 0;
    };

    // Adds one package. Returns false and fills `error` if it can't be parsed.
    bool add_package(const std::filesystem::path& path, std::string& error);
    bool add_package(DbpfPackage&& package);

    // Recursively adds every *.package under `root`, in sorted path order.
    // Packages that fail to parse are skipped and listed in `failures`.
    void add_directory(const std::filesystem::path& root, std::vector<std::string>& failures);

    std::optional<Location> find(const ResourceKey& key) const;
    std::optional<std::vector<uint8_t>> read(const ResourceKey& key, std::string& error) const;

    // All keys of one type (latest override for each).
    std::vector<ResourceKey> keys_of_type(uint32_t type) const;

    const std::vector<std::unique_ptr<DbpfPackage>>& packages() const { return m_packages; }
    Stats stats() const;

private:
    void index_package(const DbpfPackage& pkg);

    std::vector<std::unique_ptr<DbpfPackage>> m_packages;
    std::unordered_map<ResourceKey, Location, ResourceKeyHash> m_map;
    size_t m_failed = 0;
    size_t m_resources = 0;
};

} // namespace genie
