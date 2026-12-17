#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t ScenegraphTexture = 0x1C4A276C; // TXTR (RCOL with one cImageData block)
inline constexpr uint32_t ScenegraphLifo = 0xED534136;    // LIFO (cLevelInfo: one large mip stored separately)
} // namespace type_ids

enum class TextureFormat : uint32_t {
    RGBA32 = 1,
    BGR24 = 2,
    Alpha8 = 3,
    DXT1 = 4,
    DXT3 = 5,
    Luminance8 = 6,
    Luminance16 = 7,
    DXT5 = 8,
    BGR24b = 9,
};

// Image from a scenegraph TXTR resource. Mips are ordered as stored; the
// largest is the one whose decoded size matches width x height.
struct ScenegraphTexture {
    std::string name;
    int width = 0;
    int height = 0;
    TextureFormat format = TextureFormat::RGBA32;
    std::vector<std::vector<uint8_t>> mips; // raw bytes per mip (empty = external/LIFO reference)
    std::vector<std::string> lifo_names;    // per mip: name of the LIFO resource, or empty

    // Fetches the bytes of a LIFO resource by name (nullopt if unavailable).
    using LifoResolver = std::function<std::optional<std::vector<uint8_t>>(const std::string& name)>;

    // Decodes the largest available mip to RGBA8, following LIFO references
    // through `resolver` when given. Returns false with `error` set.
    bool decode_largest(std::vector<uint8_t>& rgba, int& w, int& h, std::string& error,
        const LifoResolver& resolver = nullptr) const;

    static std::optional<ScenegraphTexture> parse(std::span<const uint8_t> data, std::string& error);
};

// A LIFO resource: one mip level's pixel data stored outside its TXTR.
struct ScenegraphLifo {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data;

    static std::optional<ScenegraphLifo> parse(std::span<const uint8_t> data, std::string& error);
};

} // namespace genie
