#pragma once

#include "content/dbpf.h"
#include "content/lot_architecture.h"
#include "content/resource_index.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t CatalogFence = 0x2CB230B8;   // fence and other pattern catalog entries (property set)
inline constexpr uint32_t LotFencePosts = 0xAB4BA572;  // "cFencePostLayer": fence posts on the lot
} // namespace type_ids

namespace lot_instances {
inline constexpr uint32_t FencePosts = 0x11;
} // namespace lot_instances

// A fence style: the models (resource names without "_cres") of its rail
// for one tile, its rail across a tile's diagonal, and its post. Any may be
// empty.
struct FenceStyle {
    std::string rail;
    std::string diagonal_rail;
    std::string post;
};

// Fence catalog GUID -> style, from every catalog entry of type "fence".
std::unordered_map<uint32_t, FenceStyle> load_fence_styles(const ResourceIndex& index);

// One fence post: its level (like wall graph levels), tile corner and fence GUID.
struct FencePost {
    int32_t level = 0;
    float x = 0, y = 0;
    uint32_t guid = 0;

    static std::optional<std::vector<FencePost>> parse_all(std::span<const uint8_t> data, std::string& error);
};

// The lot's fence posts; empty when it has none.
std::vector<FencePost> load_fence_posts(const DbpfPackage& package);

// One fence model placed on the lot: `transform` (column-major, lot space,
// Z up) takes the model's own space to the lot.
struct FencePiece {
    std::string model; // resource name without "_cres"
    float transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

// Rails along every fence line of the wall graph, stretched along the line
// and sheared to follow the ground, and the posts standing at their corners.
// Lines of a fence GUID missing from `styles` are left out.
// Where a gate stands in a fence: the middle of the tile edge it fills, and
// its height. The gate takes the place of the fence's rail there.
struct FenceGap {
    float x = 0, y = 0, z = 0;
};
std::vector<FencePiece> build_fences(const LotArchitecture& arch, const std::vector<FencePost>& posts,
    const std::unordered_map<uint32_t, FenceStyle>& styles, const std::vector<FenceGap>& gaps = {});

} // namespace genie
