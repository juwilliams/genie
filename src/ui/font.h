#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>


namespace genie::gfx {
class Renderer2D;
class Texture;
}

namespace genie::ui {

struct Color;

// A TrueType font rasterized into per-size glyph atlases (Latin-1 range).
class Font {
public:
    static std::unique_ptr<Font> load(gfx::Renderer2D* renderer, const std::filesystem::path& ttf_path, std::string& error);
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    float measure(std::string_view utf8, float pixel_size);
    float line_height(float pixel_size);
    // Draws with the top-left of the line box at (x, y).
    void draw(std::string_view utf8, float x, float y, float pixel_size, const Color& color);

private:
    struct Atlas;
    Font() = default;
    Atlas& atlas(float pixel_size);

    gfx::Renderer2D* m_renderer = nullptr;
    std::vector<uint8_t> m_ttf;
    struct Info;
    std::unique_ptr<Info> m_info;
    std::unordered_map<int, std::unique_ptr<Atlas>> m_atlases;
};

// Text style table from the game's FontStyle.ini: style name -> point size.
class FontStyles {
public:
    bool load(const std::filesystem::path& ini_path);
    // Returns the pixel size for a style, or `fallback` if unknown.
    float size(std::string_view style, float fallback = 12.0f) const;
    size_t count() const { return m_sizes.size(); }

    // Parses one "Name = "Family", "Size", "Flags", id" line. Exposed for tests.
    static bool parse_line(std::string_view line, std::string& name, float& size);

private:
    std::unordered_map<std::string, float> m_sizes;
};

// Decodes UTF-8 to code points (invalid bytes become U+FFFD).
std::vector<uint32_t> decode_utf8(std::string_view s);

} // namespace genie::ui
