#pragma once

#include "content/lot_architecture.h"
#include "content/resource_index.h"

#include <memory>
#include <string>
#include <vector>

namespace genie {

// A roof style's textures, from its catalog entry (names without "_txtr").
struct RoofStyle {
    std::string top, edges, trim, under;
};

inline constexpr uint32_t kDefaultRoofStyle = 0x0CDCC049;

// Roof style GUID -> textures, from every roof catalog entry.
std::unordered_map<uint32_t, RoofStyle> load_roof_styles(const ResourceIndex& index, size_t& failures);

// A lot's roofs, built the way the game does: each sloped side is a grid of
// half-tile shingles, and roofs that meet cut their shingles against each
// other so ridges and valleys join up.
class RoofCollection {
public:
    RoofCollection(const std::vector<RoofEntry>& entries, const Array3D& elevation, int32_t base_floor);
    ~RoofCollection();
    RoofCollection(RoofCollection&&) noexcept;
    RoofCollection& operator=(RoofCollection&&) noexcept;

    // Height of the highest roof over (x, y) that starts on `level` (an
    // absolute level, as in the wall graph), lowered by `offset`; `fallback`
    // where there is none.
    float height_at(float x, float y, int32_t level, float fallback, float offset = 0) const;

    // The style of the last roof placed (the game uses one style per lot).
    uint32_t style() const { return m_style; }
    size_t size() const;

    // Builds all roofs in lot space. Each surface goes to the matching mesh;
    // their `material` fields are left as given.
    void build(LotMesh& top, LotMesh& edges, LotMesh& trim, LotMesh& under) const;

private:
    struct Roof;
    std::vector<std::unique_ptr<Roof>> m_roofs;
    uint32_t m_style = kDefaultRoofStyle;
};

} // namespace genie
