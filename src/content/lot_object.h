#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotObject = 0xFA1C39F7; // one placed object in a lot package
} // namespace type_ids

// An object placed on a lot: its model (CRES name without "_cres") and its
// position and rotation in the lot's own space (Z up).
struct LotObject {
    std::string kind; // cObject, cAnimatable, cLocomotable or cPerson
    std::string resource;
    // The materials it was saved with that aren't its model's own: (mesh
    // group, material), as its colour was picked or its script set it (the
    // phone's own handset blanked out, the real one being another object).
    std::vector<std::pair<std::string, std::string>> materials;
    float position[3] = {};
    float rotation[4] = {0, 0, 0, 1}; // quaternion x, y, z, w
    // How its model's root bones ("root_trans", "root_rot") were posed as it
    // was saved, each from the one before (a handset lifted onto its cradle).
    struct Bone {
        std::string name;
        float position[3] = {};
        float rotation[4] = {0, 0, 0, 1};
    };
    std::vector<Bone> roots;

    static std::optional<LotObject> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
