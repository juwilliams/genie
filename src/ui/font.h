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

    // The size measure() and draw() take for text whose em square is `em`
    // pixels, as the game sizes its fonts ("11" is an 11-pixel em).
    float size_for_em(float em) const;
    const std::filesystem::path& path() const { return m_path; }

    float measure(std::string_view utf8, float pixel_size);
    float line_height(float pixel_size);
    // Draws with the top-left of the line box at (x, y).
    void draw(std::string_view utf8, float x, float y, float pixel_size, const Color& color);

private:
    struct Atlas;
    Font() = default;
    Atlas& atlas(float pixel_size);

    gfx::Renderer2D* m_renderer = nullptr;
    std::filesystem::path m_path;
    std::vector<uint8_t> m_ttf;
    struct Info;
    std::unique_ptr<Info> m_info;
    std::unordered_map<int, std::unique_ptr<Atlas>> m_atlases;
};

// One style of the game's FontStyle.ini: the faces it asks for, best first,
// its size (an em, in pixels) and its weight.
struct FontStyle {
    std::vector<std::string> faces;
    float size = 11.0f;
    bool bold = false;
    bool italic = false;
};

// A font file's names, from its name table.
struct FontNames {
    std::string family;     // "Verdana"; the typographic family where there is one
    std::string subfamily;  // "Bold", "Medium Italic", ...
    std::string full;       // "Verdana Bold"
};
// Reads only the file's table directory and name table. False if it isn't a font.
bool read_font_names(const std::filesystem::path& path, FontNames& names);

// The game's text styles (FontStyle.ini), each with the font that draws it.
class FontStyles {
public:
    bool load(const std::filesystem::path& ini_path);
    // The size to draw a style at with its font (font(style)): its em, as
    // measure() and draw() take it. `fallback` for an unknown style.
    float size(std::string_view style, float fallback = 12.0f) const;
    size_t count() const { return m_styles.size(); }
    const FontStyle* style(std::string_view name) const;

    // Finds each style's face among the font files in `dirs`, in the weight
    // it asks for; a face that isn't there is drawn with a look-alike, and
    // at last with `fallback`.
    void bind_fonts(gfx::Renderer2D* renderer, const std::vector<std::filesystem::path>& dirs, const std::filesystem::path& fallback);
    // The font a style draws with ("Default" for an unknown style); null
    // before bind_fonts or when no font was found.
    Font* font(std::string_view style) const;
    std::shared_ptr<Font> shared_font(std::string_view style) const;
    // Frees the fonts' textures (before the renderer goes).
    void release_fonts();

    // Parses one "Name = "Family", "Size", "Flags", id" line. Exposed for tests.
    static bool parse_line(std::string_view line, std::string& name, float& size);
    static bool parse_style(std::string_view line, std::string& name, FontStyle& style);

private:
    struct Bound {
        std::shared_ptr<Font> font;
        bool own = false; // the face the style names, rather than a look-alike
    };
    const Bound* bound(std::string_view style) const;
    std::unordered_map<std::string, FontStyle> m_styles;
    std::unordered_map<std::string, Bound> m_fonts; // by style
};

// Decodes UTF-8 to code points (invalid bytes become U+FFFD).
std::vector<uint32_t> decode_utf8(std::string_view s);

} // namespace genie::ui
