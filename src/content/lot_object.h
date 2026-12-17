#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotObject = 0xFA1C39F7; // one placed object in a lot package
} // namespace type_ids

// An object placed on a lot: its model (CRES name without "_cres") and its
// position and rotation in the lot's own space (Z up).
struct LotObject {
    std::string kind; // cObject, cAnimatable, cLocomotable or cPerson
    std::string resource;
    float position[3] = {};
    float rotation[4] = {0, 0, 0, 1}; // quaternion x, y, z, w

    static std::optional<LotObject> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
