#include "ui/font.h"

#include "gfx/renderer2d.h"
#include "ui/ui_script.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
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
    f->m_path = path;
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

float Font::size_for_em(float em) const
{
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&m_info->info, &ascent, &descent, &gap);
    return em * static_cast<float>(ascent - descent) * stbtt_ScaleForMappingEmToPixels(&m_info->info, 1.0f);
}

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

namespace {

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Letters and digits only, lower case, without the foundry's and the
// package's tags: "ITC Benguiat Gothic Std" -> "benguiatgothic".
std::string face_key(std::string_view s)
{
    std::string words, out;
    for (char c : s) words += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : ' ';
    std::istringstream in(words);
    for (std::string w; in >> w;) {
        if (w == "itc" || w == "std" || w == "lt" || w == "pro") continue;
        out += w;
    }
    // "HelveticaNeueLT": the tag run into the name.
    if (const size_t at = out.find("neuelt"); at != std::string::npos) out.erase(at + 4, 2);
    return out;
}

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3]; }

// Fonts a face the game asks for is drawn with when it isn't installed:
// the nearest in look among fonts most systems have.
std::vector<std::string> look_alikes(std::string_view face)
{
    const std::string k = face_key(face);
    // Benguiat Gothic: round, a big x-height; Tahoma Bold is nearest in width.
    if (k.find("benguiat") != std::string::npos) return {"Tahoma", "Verdana", "DejaVu Sans", "Arial", "Liberation Sans"};
    if (k.find("helvetica") != std::string::npos) return {"Helvetica Neue", "Helvetica", "Arial", "Liberation Sans", "DejaVu Sans"};
    return {"Arial", "Liberation Sans", "DejaVu Sans"};
}

struct FontFile {
    std::filesystem::path path;
    FontNames names;
};

} // namespace

bool read_font_names(const std::filesystem::path& path, FontNames& names)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    auto read_at = [&](uint64_t at, size_t n, std::vector<uint8_t>& out) {
        out.assign(n, 0);
        in.clear();
        in.seekg(static_cast<std::streamoff>(at));
        in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(n));
        return static_cast<size_t>(in.gcount()) == n;
    };
    std::vector<uint8_t> head;
    if (!read_at(0, 12, head)) return false;
    uint64_t base = 0;
    // A collection: its first font.
    if (std::memcmp(head.data(), "ttcf", 4) == 0) {
        std::vector<uint8_t> off;
        if (!read_at(12, 4, off)) return false;
        base = be32(off.data());
        if (!read_at(base, 12, head)) return false;
    }
    const uint32_t tag = be32(head.data());
    if (tag != 0x00010000 && tag != 0x4F54544F /* OTTO */ && tag != 0x74727565 /* true */) return false;
    const uint16_t tables = be16(head.data() + 4);
    std::vector<uint8_t> dir;
    if (tables == 0 || tables > 200 || !read_at(base + 12, tables * 16u, dir)) return false;
    uint32_t name_at = 0, name_len = 0;
    for (uint16_t i = 0; i < tables; ++i) {
        if (std::memcmp(dir.data() + i * 16, "name", 4) == 0) {
            name_at = be32(dir.data() + i * 16 + 8);
            name_len = be32(dir.data() + i * 16 + 12);
        }
    }
    std::vector<uint8_t> t;
    if (!name_at || name_len < 6 || name_len > (1u << 20) || !read_at(name_at, name_len, t)) return false;
    const uint16_t count = be16(t.data() + 2), strings = be16(t.data() + 4);
    std::string found[17];
    int quality[17] = {};
    for (uint16_t i = 0; i < count && 6 + (i + 1) * 12u <= t.size(); ++i) {
        const uint8_t* r = t.data() + 6 + i * 12;
        const uint16_t platform = be16(r), encoding = be16(r + 2), language = be16(r + 4), id = be16(r + 6);
        const uint16_t len = be16(r + 8), off = be16(r + 10);
        if (id >= 17 || static_cast<size_t>(strings) + off + len > t.size()) continue;
        const uint8_t* str = t.data() + strings + off;
        std::string value;
        int q = 0;
        if (platform == 3 && (encoding == 1 || encoding == 0)) {
            for (uint16_t k = 0; k + 1 < len; k += 2) {
                const uint16_t c = be16(str + k);
                value += c < 0x80 ? static_cast<char>(c) : '?';
            }
            q = language == 0x0409 ? 3 : 2;
        } else if (platform == 1 && encoding == 0) {
            value.assign(reinterpret_cast<const char*>(str), len);
            q = 1;
        } else {
            continue;
        }
        if (q > quality[id]) {
            quality[id] = q;
            found[id] = value;
        }
    }
    names.family = !found[16].empty() ? found[16] : found[1];
    names.subfamily = found[2];
    names.full = found[4];
    // With a typographic family ("Benguiat Gothic Std"), the legacy one
    // carries the weight ("Benguiat Gothic Std Medium"): keep it with the subfamily.
    if (!found[16].empty() && found[1].size() > found[16].size() && found[1].starts_with(found[16])) {
        names.subfamily = found[1].substr(found[16].size()) + " " + found[2];
    }
    return !names.family.empty();
}

bool FontStyles::parse_style(std::string_view line, std::string& name, FontStyle& style)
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
    // Quoted fields: "Family, Fallback", "Size", "Flags".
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
    style = FontStyle{};
    std::string_view faces = fields[0];
    while (!faces.empty()) {
        const size_t comma = faces.find(',');
        const std::string_view face = trim(faces.substr(0, comma));
        if (!face.empty()) style.faces.emplace_back(face);
        if (comma == std::string_view::npos) break;
        faces.remove_prefix(comma + 1);
    }
    style.size = std::strtof(std::string(fields[1]).c_str(), nullptr);
    if (fields.size() >= 3) {
        std::string_view flags = fields[2];
        while (!flags.empty()) {
            const size_t bar = flags.find('|');
            const std::string flag = lower(trim(flags.substr(0, bar)));
            if (flag == "bold") style.bold = true;
            if (flag == "italic") style.italic = true;
            if (bar == std::string_view::npos) break;
            flags.remove_prefix(bar + 1);
        }
    }
    return style.size > 0;
}

bool FontStyles::parse_line(std::string_view line, std::string& name, float& size)
{
    FontStyle style;
    if (!parse_style(line, name, style)) return false;
    size = style.size;
    return true;
}

bool FontStyles::load(const std::filesystem::path& ini_path)
{
    std::ifstream in(ini_path, std::ios::binary);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        std::string name;
        FontStyle style;
        if (parse_style(line, name, style)) m_styles[lower(name)] = std::move(style);
    }
    return !m_styles.empty();
}

const FontStyle* FontStyles::style(std::string_view name) const
{
    auto it = m_styles.find(lower(name));
    return it == m_styles.end() ? nullptr : &it->second;
}

void FontStyles::bind_fonts(gfx::Renderer2D* renderer, const std::vector<std::filesystem::path>& dirs, const std::filesystem::path& fallback)
{
    // Every font file in the folders (two levels down), by its names.
    std::vector<FontFile> files;
    for (const auto& dir : dirs) {
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec)) continue;
        for (auto it = std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it.depth() > 2) it.disable_recursion_pending();
            const std::string ext = lower(it->path().extension().string());
            if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;
            FontFile f{it->path(), {}};
            if (read_font_names(f.path, f.names)) files.push_back(std::move(f));
        }
    }
    // The best file for a face in a weight: its family (or full name), then
    // the weight and slant asked for, then the face's own weight word
    // ("Medium").
    auto find = [&](std::string_view face, bool bold, bool italic) -> const FontFile* {
        const std::string want = face_key(face);
        const FontFile* best = nullptr;
        int best_score = -1;
        for (const FontFile& f : files) {
            const std::string family = face_key(f.names.family), full = face_key(f.names.full);
            if (family.empty()) continue;
            const bool named = family == want || full == want || (want.starts_with(family) && want.size() > family.size());
            if (!named) continue;
            const std::string sub = lower(f.names.subfamily + " " + f.names.full);
            const bool is_bold = sub.find("bold") != std::string::npos || sub.find("heavy") != std::string::npos ||
                                 sub.find("black") != std::string::npos;
            const bool is_italic = sub.find("italic") != std::string::npos || sub.find("oblique") != std::string::npos;
            int score = 0;
            if (is_bold == bold) score += 8;
            if (is_italic == italic) score += 4;
            if (bold && sub.find("bold") != std::string::npos && sub.find("semi") == std::string::npos && sub.find("extra") == std::string::npos) score += 2;
            if (want.size() > family.size() && sub.find(want.substr(family.size(), 3)) != std::string::npos) score += 2;
            if (full == want) score += 1;
            if (score > best_score) {
                best_score = score;
                best = &f;
            }
        }
        return best;
    };
    std::unordered_map<std::string, std::shared_ptr<Font>> loaded; // by path
    auto open = [&](const std::filesystem::path& path) -> std::shared_ptr<Font> {
        const std::string key = path.string();
        if (auto it = loaded.find(key); it != loaded.end()) return it->second;
        std::string error;
        std::shared_ptr<Font> font = Font::load(renderer, path, error);
        loaded[key] = font;
        return font;
    };
    m_fonts.clear();
    for (const auto& [name, style] : m_styles) {
        std::shared_ptr<Font> font;
        std::vector<std::string> faces = style.faces;
        for (const std::string& face : style.faces) {
            for (std::string& alike : look_alikes(face)) faces.push_back(std::move(alike));
        }
        bool own = false; // one of the faces the style asks for, not a look-alike
        for (size_t i = 0; i < faces.size() && !font; ++i) {
            if (const FontFile* f = find(faces[i], style.bold, style.italic)) font = open(f->path);
            own = font && i < style.faces.size();
        }
        if (!font && !fallback.empty()) font = open(fallback);
        if (font) m_fonts[name] = {font, own};
    }
}

const FontStyles::Bound* FontStyles::bound(std::string_view style) const
{
    auto it = m_fonts.find(lower(style));
    if (it == m_fonts.end()) it = m_fonts.find("default");
    return it == m_fonts.end() ? nullptr : &it->second;
}

Font* FontStyles::font(std::string_view style) const { return shared_font(style).get(); }

std::shared_ptr<Font> FontStyles::shared_font(std::string_view style) const
{
    const Bound* b = bound(style);
    return b ? b->font : nullptr;
}

void FontStyles::release_fonts() { m_fonts.clear(); }

float FontStyles::size(std::string_view style, float fallback) const
{
    const FontStyle* s = this->style(style);
    if (!s) s = this->style("default");
    if (!s) return fallback;
    // The game's sizes are the height of a line of the face (its ascent
    // and descent), which is how measure() and draw() take a size. A
    // look-alike is sized to the em the game's face would have:
    // Benguiat Gothic's line is 1.25 of its em, Helvetica Neue's 1.2.
    const Bound* b = bound(style);
    if (!b || b->own || s->faces.empty()) return s->size;
    const float line = face_key(s->faces.front()).find("benguiat") != std::string::npos ? 1.25f : 1.2f;
    return b->font->size_for_em(s->size / line);
}

} // namespace genie::ui
