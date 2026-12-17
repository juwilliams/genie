#include "content/neighborhood.h"

#include "content/binary_reader.h"
#include "content/dbpf.h"
#include "content/string_table.h"

#include <algorithm>
#include <format>

namespace genie {
namespace {

std::string read_prefixed_string(BinaryReader& r)
{
    const uint32_t len = r.u32();
    if (len > r.remaining()) {
        r.skip(r.remaining() + 1); // marks the reader as failed
        return {};
    }
    return r.fixed_string(len);
}

} // namespace

std::optional<NeighborhoodInfo> NeighborhoodInfo::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    NeighborhoodInfo info;
    info.version = r.u32();
    info.prefix = read_prefixed_string(r);
    info.id = r.u32();
    if (info.version >= 5) {
        info.type = static_cast<NeighborhoodType>(r.u32());
        info.sub_prefix = read_prefixed_string(r);
    }
    if (!r.ok()) {
        error = "neighborhood info truncated";
        return std::nullopt;
    }
    return info;
}

std::vector<Neighborhood> discover_neighborhoods(const std::filesystem::path& root, uint8_t language,
    std::vector<std::string>& failures)
{
    std::vector<Neighborhood> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return out;

    std::vector<std::filesystem::path> folders;
    for (auto& e : std::filesystem::directory_iterator(root, ec)) {
        if (e.is_directory(ec)) folders.push_back(e.path());
    }
    std::sort(folders.begin(), folders.end());

    for (const auto& folder : folders) {
        const std::string prefix = folder.filename().string();
        const auto pkg_path = folder / (prefix + "_Neighborhood.package");
        if (!std::filesystem::is_regular_file(pkg_path, ec)) continue;

        std::string error;
        auto pkg = DbpfPackage::open(pkg_path, error);
        if (!pkg) {
            failures.push_back(error);
            continue;
        }

        Neighborhood n;
        n.package_path = pkg_path;
        n.thumbnail_path = folder / (prefix + "_Neighborhood.png");
        n.info.prefix = prefix;

        for (const auto& e : pkg->entries()) {
            if (e.key.type == type_ids::NeighborhoodInfo) {
                auto data = pkg->read(e, error);
                auto info = data ? NeighborhoodInfo::parse(*data, error) : std::nullopt;
                if (info) n.info = *info;
                else failures.push_back(std::format("{}: {}", prefix, error));
            } else if (e.key.type == type_ids::CatalogStrings && n.name.empty()) {
                auto data = pkg->read(e, error);
                auto table = data ? StringTable::parse(*data, error) : std::nullopt;
                if (table) {
                    n.name = table->get(0, language).value_or("");
                    n.description = table->get(1, language).value_or("");
                }
            }
        }
        if (n.name.empty()) n.name = n.info.prefix;
        out.push_back(std::move(n));
    }
    return out;
}

} // namespace genie
