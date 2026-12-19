#include "content/resource_index.h"

#include "core/log.h"

#include <algorithm>
#include <format>

namespace genie {

bool ResourceIndex::add_package(const std::filesystem::path& path, std::string& error, uint8_t layer)
{
    auto pkg = DbpfPackage::open(path, error);
    if (!pkg) {
        ++m_failed;
        return false;
    }
    return add_package(std::move(*pkg), layer);
}

bool ResourceIndex::add_package(DbpfPackage&& package, uint8_t layer)
{
    m_packages.push_back(std::make_unique<DbpfPackage>(std::move(package)));
    index_package(*m_packages.back(), layer);
    return true;
}

void ResourceIndex::index_package(const DbpfPackage& pkg, uint8_t layer)
{
    for (const auto& e : pkg.entries()) {
        if (e.key.type == type_ids::Directory) {
            continue;
        }
        Location& slot = m_map[e.key];
        if (slot.package && slot.layer < layer) ++m_overridden;
        slot = Location{&pkg, &e, layer};
        ++m_resources;
    }
}

void ResourceIndex::add_directory(const std::filesystem::path& root, std::vector<std::string>& failures, uint8_t layer)
{
    std::vector<std::filesystem::path> paths;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) {
            break;
        }
        if (it->is_regular_file(ec)) {
            auto ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".package") {
                paths.push_back(it->path());
            }
        }
    }
    std::sort(paths.begin(), paths.end());

    for (const auto& p : paths) {
        std::string error;
        if (!add_package(p, error, layer)) {
            failures.push_back(error);
            log::warn("Skipping package: {}", error);
        }
    }
}

std::optional<ResourceIndex::Location> ResourceIndex::find(const ResourceKey& key) const
{
    auto it = m_map.find(key);
    if (it == m_map.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<std::vector<uint8_t>> ResourceIndex::read(const ResourceKey& key, std::string& error) const
{
    auto loc = find(key);
    if (!loc) {
        error = std::format("resource {} not found", key);
        return std::nullopt;
    }
    return loc->package->read(*loc->entry, error);
}

std::vector<ResourceKey> ResourceIndex::keys_of_type(uint32_t type) const
{
    std::vector<ResourceKey> out;
    for (const auto& [k, loc] : m_map) {
        if (k.type == type) {
            out.push_back(k);
        }
    }
    std::sort(out.begin(), out.end(), [](const ResourceKey& a, const ResourceKey& b) {
        return std::tie(a.group, a.instance_high, a.instance) < std::tie(b.group, b.instance_high, b.instance);
    });
    return out;
}

ResourceIndex::Stats ResourceIndex::stats() const
{
    return Stats{m_packages.size(), m_failed, m_resources, m_map.size(), m_overridden};
}

} // namespace genie
