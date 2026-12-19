#include "content/behavior.h"

#include <cstring>
#include <format>

namespace genie {
namespace {

std::string name_of(std::span<const uint8_t> data)
{
    const char* p = reinterpret_cast<const char*>(data.data());
    return std::string(p, strnlen(p, 64));
}

uint16_t u16(std::span<const uint8_t> d, size_t at) { return static_cast<uint16_t>(d[at] | d[at + 1] << 8); }

// Old formats keep branch targets in a byte: 0xFD-0xFF are error, true and
// false (one above the wide formats' 0xFFFC-0xFFFE).
uint16_t widen(uint8_t target)
{
    switch (target) {
    case 0xFD: return BehaviorInstruction::kError;
    case 0xFE: return BehaviorInstruction::kReturnTrue;
    case 0xFF: return BehaviorInstruction::kReturnFalse;
    default: return target;
    }
}

} // namespace

std::optional<Behavior> Behavior::parse(std::span<const uint8_t> data, std::string& error)
{
    // A 64-byte name; the format, the instruction count, type, argument and
    // local counts, flags and a tree version; then the instructions.
    constexpr size_t kHeader = 64 + 12;
    if (data.size() < kHeader) {
        error = "behaviour too short";
        return std::nullopt;
    }
    Behavior b;
    b.name = name_of(data);
    b.format = u16(data, 64);
    const uint16_t count = u16(data, 66);
    b.type = data[68];
    b.arg_count = data[69];
    b.local_count = data[70];
    b.flags = data[71];
    std::memcpy(&b.tree_version, data.data() + 72, 4);
    // Instruction layouts by format: targets in a byte until 0x8007, a node
    // version from 0x8005, 16 operand bytes from 0x8003 (8 before).
    size_t size = 0;
    if (b.format >= 0x8007) size = 23;
    else if (b.format >= 0x8005) size = 21;
    else if (b.format >= 0x8003) size = 20;
    else if (b.format >= 0x8000) size = 12;
    else {
        error = std::format("behaviour format 0x{:04X} not supported", b.format);
        return std::nullopt;
    }
    if (kHeader + static_cast<size_t>(count) * size > data.size()) {
        error = "behaviour cut short";
        return std::nullopt;
    }
    b.code.reserve(count);
    for (size_t i = 0, at = kHeader; i < count; ++i, at += size) {
        BehaviorInstruction ins;
        ins.opcode = u16(data, at);
        size_t operands = 0;
        if (b.format >= 0x8007) {
            ins.on_true = u16(data, at + 2);
            ins.on_false = u16(data, at + 4);
            ins.version = data[at + 6];
            operands = at + 7;
        } else {
            ins.on_true = widen(data[at + 2]);
            ins.on_false = widen(data[at + 3]);
            if (b.format >= 0x8005) {
                ins.version = data[at + 4];
                operands = at + 5;
            } else {
                operands = at + 4;
            }
        }
        const size_t n = b.format >= 0x8003 ? 16 : 8;
        std::memcpy(ins.operands.data(), data.data() + operands, n);
        b.code.push_back(ins);
    }
    return b;
}

std::optional<BehaviorConstants> BehaviorConstants::parse(std::span<const uint8_t> data, std::string& error)
{
    // A 64-byte name, a count byte, a flag byte, then the values.
    if (data.size() < 66) {
        error = "constants too short";
        return std::nullopt;
    }
    BehaviorConstants c;
    c.name = name_of(data);
    const size_t count = data[64];
    if (66 + count * 2 > data.size()) {
        error = "constants cut short";
        return std::nullopt;
    }
    for (size_t i = 0; i < count; ++i) c.values.push_back(static_cast<int16_t>(u16(data, 66 + i * 2)));
    return c;
}

} // namespace genie
