#include "ui/font.h"

#include "gfx/renderer2d.h"
#include "ui/ui_script.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include <stb_truetype.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace genie::ui {

namespace {
constexpr int kFirstChar = 32;
constexpr int kCharCount = 224; // 32..255
constexpr int kAtlasSize = 1024;
} // namespace

struct Font::Info {
    stbtt_fontinfo info{};
};

struct Font::Atlas {
    std::unique_ptr<gfx::Texture> texture;
    stbtt_bakedchar chars[kCharCount]{};
    float ascent = 0;
    float line_height = 0;
};

std::vector<uint32_t> decode_utf8(std::string_view s)
{
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<uint8_t>(s[i]);
        int len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        uint32_t cp = len == 1 ? c : c & (0xFF >> (len + 1));
        bool ok = true;
        for (int k = 1; k < len; ++k) {
            const auto cc = static_cast<uint8_t>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        out.push_back(ok ? cp : 0xFFFD);
        i += ok ? len : 1;
    }
    return out;
}

std::unique_ptr<Font> Font::load(gfx::Renderer2D* renderer, const std::filesystem::path& path, std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open font " + path.string();
        return nullptr;
    }
    std::unique_ptr<Font> f(new Font());
    f->m_renderer = renderer;
    f->m_ttf.assign(std::istreambuf_iterator<char>(in), {});
    f->m_info = std::make_unique<Info>();
    if (!stbtt_InitFont(&f->m_info->info, f->m_ttf.data(), stbtt_GetFontOffsetForIndex(f->m_ttf.data(), 0))) {
        error = "not a TrueType font: " + path.string();
        return nullptr;
    }
    return f;
}

Font::~Font() = default;

Font::Atlas& Font::atlas(float pixel_size)
{
    const int key = std::max(4, static_cast<int>(std::lround(pixel_size)));
    if (auto it = m_atlases.find(key); it != m_atlases.end()) return *it->second;

    auto a = std::make_unique<Atlas>();
    std::vector<uint8_t> alpha(kAtlasSize * kAtlasSize);
    stbtt_BakeFontBitmap(m_ttf.data(), stbtt_GetFontOffsetForIndex(m_ttf.data(), 0), static_cast<float>(key),
        alpha.data(), kAtlasSize, kAtlasSize, kFirstChar, kCharCount, a->chars);

    std::vector<uint8_t> rgba(alpha.size() * 4);
    for (size_t i = 0; i < alpha.size(); ++i) {
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255;
        rgba[i * 4 + 3] = alpha[i];
    }
    a->texture = m_renderer->create_texture(kAtlasSize, kAtlasSize, rgba.data());

    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&m_info->info, &ascent, &descent, &gap);
    const float scale = stbtt_ScaleForPixelHeight(&m_info->info, static_cast<float>(key));
    a->ascent = ascent * scale;
    a->line_height = (ascent - descent + gap) * scale;

    auto& ref = *a;
    m_atlases[key] = std::move(a);
    return ref;
}

float Font::line_height(float pixel_size) { return atlas(pixel_size).line_height; }

float Font::measure(std::string_view utf8, float pixel_size)
{
    Atlas& a = atlas(pixel_size);
    float w = 0;
    for (uint32_t cp : decode_utf8(utf8)) {
        if (cp < kFirstChar || cp >= kFirstChar + kCharCount) cp = '?';
        w += a.chars[cp - kFirstChar].xadvance;
    }
    return w;
}

void Font::draw(std::string_view utf8, float x, float y, float pixel_size, const Color& color)
{
    Atlas& a = atlas(pixel_size);
    if (!a.texture) return;
    const gfx::Color tint{color.r, color.g, color.b, color.a};
    float pen_x = x;
    float pen_y = y + a.ascent;
    for (uint32_t cp : decode_utf8(utf8)) {
        if (cp < kFirstChar || cp >= kFirstChar + kCharCount) cp = '?';
        stbtt_aligned_quad q;
        stbtt_GetBakedQuad(a.chars, kAtlasSize, kAtlasSize, static_cast<int>(cp - kFirstChar), &pen_x, &pen_y, &q, 1);
        const gfx::FRect src{q.s0 * kAtlasSize, q.t0 * kAtlasSize, (q.s1 - q.s0) * kAtlasSize, (q.t1 - q.t0) * kAtlasSize};
        const gfx::FRect dst{q.x0, q.y0, q.x1 - q.x0, q.y1 - q.y0};
        if (dst.w > 0 && dst.h > 0) m_renderer->draw(*a.texture, &src, dst, tint);
    }
}

bool FontStyles::parse_line(std::string_view line, std::string& name, float& size)
{
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) return false;
    auto trim = [](std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    };
    name = std::string(trim(line.substr(0, eq)));
    if (name.empty() || name.front() == ';' || name.front() == '[') return false;
    // Quoted fields: "Family", "Size", "Flags".
    std::vector<std::string_view> fields;
    std::string_view rest = line.substr(eq + 1);
    while (true) {
        const size_t a = rest.find('"');
        if (a == std::string_view::npos) break;
        const size_t b = rest.find('"', a + 1);
        if (b == std::string_view::npos) break;
        fields.push_back(rest.substr(a + 1, b - a - 1));
        rest.remove_prefix(b + 1);
    }
    if (fields.size() < 2) return false;
    size = std::strtof(std::string(fields[1]).c_str(), nullptr);
    return size > 0;
}

bool FontStyles::load(const std::filesystem::path& ini_path)
{
    std::ifstream in(ini_path, std::ios::binary);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        std::string name;
        float size = 0;
        if (parse_line(line, name, size)) {
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            m_sizes[name] = size;
        }
    }
    return !m_sizes.empty();
}

float FontStyles::size(std::string_view style, float fallback) const
{
    std::string key(style);
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto it = m_sizes.find(key);
    return it == m_sizes.end() ? fallback : it->second;
}

} // namespace genie::ui
