#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t NeighborhoodInfo = 0xAC8A7A2E;
inline constexpr uint32_t CatalogStrings = 0x43545353; // CTSS: same layout as STR#
} // namespace type_ids

enum class NeighborhoodType : uint32_t {
    Main = 1,
    Campus,
    Downtown,
    Suburb,
    Village,
    Lakes,
    Island,
};

struct NeighborhoodInfo {
    uint32_t version = 0;
    std::string prefix;      // e.g. "N001"
    uint32_t id = 0;
    NeighborhoodType type = NeighborhoodType::Main;
    std::string sub_prefix;

    static std::optional<NeighborhoodInfo> parse(std::span<const uint8_t> data, std::string& error);
};

struct Neighborhood {
    NeighborhoodInfo info;
    std::filesystem::path package_path;   // .../N001/N001_Neighborhood.package
    std::filesystem::path thumbnail_path; // .../N001/N001_Neighborhood.png (may not exist)
    std::string name;                     // localized, from the package's CTSS
    std::string description;

    std::filesystem::path folder() const { return package_path.parent_path(); }
    // Shown in the main-menu chooser (main neighborhoods, not the tutorial).
    bool show_in_chooser() const { return info.type == NeighborhoodType::Main && info.prefix != "Tutorial"; }
};

// Finds every */<prefix>_Neighborhood.package under `neighborhoods_root`
// (e.g. TSData/Res/UserData/Neighborhoods), sorted by folder name.
std::vector<Neighborhood> discover_neighborhoods(const std::filesystem::path& neighborhoods_root, uint8_t language,
    std::vector<std::string>& failures);

} // namespace genie
