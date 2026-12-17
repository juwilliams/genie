#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

enum class ImageFormat { Unknown, Jpeg, Png, Tga, Bmp };

const char* image_format_name(ImageFormat f);

// Detects the container format of a raw image resource by its header bytes.
// TGA has no magic number, so it is the fallback when the header looks sane.
ImageFormat detect_image_format(std::span<const uint8_t> data);

struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba; // width * height * 4, top-down
};

// Decodes JPG/PNG/TGA/BMP into RGBA8.
std::optional<Image> decode_image(std::span<const uint8_t> data, std::string& error);

} // namespace genie
