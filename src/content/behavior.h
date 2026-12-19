#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t Behavior = 0x42484156;          // BHAV: a behaviour script (a tree of instructions)
inline constexpr uint32_t BehaviorConstants = 0x42434F4E; // BCON: tuning constants scripts read
} // namespace type_ids

namespace group_ids {
inline constexpr uint32_t GlobalBehavior = 0x7FD46CD0; // scripts every object can call (ids 0x100-0xFFF)
} // namespace group_ids

// One step of a behaviour script: an opcode (a primitive below 0x100, else
// another script to call), where to go next when it returns true or false,
// and its operands.
struct BehaviorInstruction {
    uint16_t opcode = 0;
    uint16_t on_true = 0, on_false = 0;
    uint8_t version = 0;
    std::array<uint8_t, 16> operands{};

    // Branch targets past the last instruction.
    static constexpr uint16_t kError = 0xFFFC;
    static constexpr uint16_t kReturnTrue = 0xFFFD;
    static constexpr uint16_t kReturnFalse = 0xFFFE;

    uint16_t operand16(size_t at) const { return static_cast<uint16_t>(operands[at] | operands[at + 1] << 8); }
};

struct Behavior {
    std::string name;
    uint16_t format = 0;
    uint8_t type = 0;
    uint8_t arg_count = 0;
    uint8_t local_count = 0;
    uint8_t flags = 0;
    uint32_t tree_version = 0;
    std::vector<BehaviorInstruction> code;

    static std::optional<Behavior> parse(std::span<const uint8_t> data, std::string& error);
};

// A BCON: named signed 16-bit constants.
struct BehaviorConstants {
    std::string name;
    std::vector<int16_t> values;

    static std::optional<BehaviorConstants> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
