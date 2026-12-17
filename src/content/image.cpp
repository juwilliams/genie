#include "content/image.h"

#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_FAILURE_USERMSG
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include <stb_image.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace genie {

const char* image_format_name(ImageFormat f)
{
    switch (f) {
    case ImageFormat::Jpeg: return "jpeg";
    case ImageFormat::Png: return "png";
    case ImageFormat::Tga: return "tga";
    case ImageFormat::Bmp: return "bmp";
    default: return "unknown";
    }
}

ImageFormat detect_image_format(std::span<const uint8_t> d)
{
    if (d.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return ImageFormat::Jpeg;
    if (d.size() >= 8 && std::memcmp(d.data(), "\x89PNG\r\n\x1a\n", 8) == 0) return ImageFormat::Png;
    if (d.size() >= 2 && d[0] == 'B' && d[1] == 'M') return ImageFormat::Bmp;
    // TGA: color-map type 0/1 and an image type stb understands.
    if (d.size() >= 18 && d[1] <= 1) {
        const uint8_t t = d[2];
        if (t == 1 || t == 2 || t == 3 || t == 9 || t == 10 || t == 11) return ImageFormat::Tga;
    }
    return ImageFormat::Unknown;
}

std::optional<Image> decode_image(std::span<const uint8_t> data, std::string& error)
{
    int w = 0, h = 0, comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &comp, 4);
    if (!pixels) {
        error = stbi_failure_reason();
        return std::nullopt;
    }
    Image img;
    img.width = w;
    img.height = h;
    img.rgba.assign(pixels, pixels + static_cast<size_t>(w) * h * 4);
    stbi_image_free(pixels);
    return img;
}

} // namespace genie
