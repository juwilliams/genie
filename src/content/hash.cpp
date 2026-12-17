#include "content/hash.h"

#include <cctype>
#include <string>

namespace genie {
namespace {

std::string normalize(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

} // namespace

uint32_t crc24(std::string_view s)
{
    uint32_t crc = 0xB704CE;
    for (unsigned char b : s) {
        crc ^= static_cast<uint32_t>(b) << 16;
        for (int i = 0; i < 8; ++i) {
            crc <<= 1;
            if (crc & 0x1000000) crc ^= 0x864CFB;
        }
    }
    return crc & 0xFFFFFF;
}

uint32_t crc32_mpeg2(std::string_view s)
{
    uint32_t crc = 0xFFFFFFFF;
    for (unsigned char b : s) {
        crc ^= static_cast<uint32_t>(b) << 24;
        for (int i = 0; i < 8; ++i) crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
    }
    return crc;
}

uint32_t instance_hash(std::string_view name) { return crc24(normalize(name)) | 0xFF000000; }
uint32_t instance_high_hash(std::string_view name) { return crc32_mpeg2(normalize(name)); }
uint32_t group_hash(std::string_view name) { return crc24(normalize(name)) | 0x7F000000; }

ResourceKey key_from_name(std::string_view name, uint32_t group, uint32_t type)
{
    return ResourceKey{type, group, instance_hash(name), instance_high_hash(name)};
}

} // namespace genie
