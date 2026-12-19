#include "content/cursor_file.h"

#include "content/image.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace genie {

namespace {

uint16_t u16(std::span<const uint8_t> d, size_t at) { return static_cast<uint16_t>(d[at] | (d[at + 1] << 8)); }
uint32_t u32(std::span<const uint8_t> d, size_t at)
{
    return static_cast<uint32_t>(d[at]) | (static_cast<uint32_t>(d[at + 1]) << 8) | (static_cast<uint32_t>(d[at + 2]) << 16)
        | (static_cast<uint32_t>(d[at + 3]) << 24);
}
int32_t i32(std::span<const uint8_t> d, size_t at) { return static_cast<int32_t>(u32(d, at)); }

// A Windows bitmap as cursors and icons store it: a BITMAPINFOHEADER whose
// height counts the colour picture and the AND mask, then the palette, the
// colour rows and the mask rows, all bottom-up and padded to 4 bytes.
std::optional<CursorFrame> decode_dib(std::span<const uint8_t> d, std::string& error)
{
    if (d.size() < 40 || u32(d, 0) < 40) {
        error = "bad cursor bitmap header";
        return std::nullopt;
    }
    const uint32_t header = u32(d, 0);
    const int w = i32(d, 4);
    const int h = i32(d, 8) / 2;
    const int bpp = u16(d, 14);
    const uint32_t compression = u32(d, 16);
    uint32_t colors = u32(d, 32);
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || compression != 0
        || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32)) {
        error = std::format("unsupported cursor bitmap ({}x{}, {} bits, compression {})", w, h, bpp, compression);
        return std::nullopt;
    }
    if (bpp <= 8 && colors == 0) colors = 1u << bpp;
    if (bpp > 8) colors = 0;
    const size_t palette_at = header;
    const size_t pixels_at = palette_at + static_cast<size_t>(colors) * 4;
    const size_t color_stride = ((static_cast<size_t>(w) * bpp + 31) / 32) * 4;
    const size_t mask_stride = ((static_cast<size_t>(w) + 31) / 32) * 4;
    const size_t mask_at = pixels_at + color_stride * static_cast<size_t>(h);
    const bool has_mask = mask_at + mask_stride * static_cast<size_t>(h) <= d.size();
    if (mask_at > d.size()) {
        error = "cursor bitmap is cut short";
        return std::nullopt;
    }

    CursorFrame f;
    f.width = w;
    f.height = h;
    f.rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    bool any_alpha = false;
    for (int y = 0; y < h; ++y) {
        const size_t row = pixels_at + color_stride * static_cast<size_t>(h - 1 - y);
        for (int x = 0; x < w; ++x) {
            uint8_t* out = &f.rgba[(static_cast<size_t>(y) * w + x) * 4];
            uint8_t b = 0, g = 0, r = 0, a = 255;
            if (bpp == 32) {
                const size_t p = row + static_cast<size_t>(x) * 4;
                b = d[p], g = d[p + 1], r = d[p + 2], a = d[p + 3];
                any_alpha |= a != 0;
            } else if (bpp == 24) {
                const size_t p = row + static_cast<size_t>(x) * 3;
                b = d[p], g = d[p + 1], r = d[p + 2];
            } else {
                const size_t bit = static_cast<size_t>(x) * bpp;
                const uint8_t byte = d[row + bit / 8];
                const uint32_t index = (byte >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
                if (index < colors) {
                    const size_t p = palette_at + index * 4;
                    b = d[p], g = d[p + 1], r = d[p + 2];
                }
            }
            out[0] = r, out[1] = g, out[2] = b, out[3] = a;
        }
    }
    // Without alpha in the picture the AND mask says what's see-through.
    if (!(bpp == 32 && any_alpha) && has_mask) {
        for (int y = 0; y < h; ++y) {
            const size_t row = mask_at + mask_stride * static_cast<size_t>(h - 1 - y);
            for (int x = 0; x < w; ++x) {
                const bool clear = (d[row + static_cast<size_t>(x) / 8] >> (7 - x % 8)) & 1;
                uint8_t* out = &f.rgba[(static_cast<size_t>(y) * w + x) * 4];
                // A clear pixel with colour would invert the screen; show it as black
                // edging instead, which is how such pixels look on a light background.
                if (clear) out[3] = (out[0] | out[1] | out[2]) ? 255 : 0;
                if (clear && out[3]) out[0] = out[1] = out[2] = 0;
            }
        }
    } else if (!(bpp == 32 && any_alpha)) {
        for (size_t i = 3; i < f.rgba.size(); i += 4) f.rgba[i] = 255;
    }
    return f;
}

} // namespace

std::optional<CursorFrame> decode_cur(std::span<const uint8_t> d, std::string& error)
{
    if (d.size() < 6 || u16(d, 0) != 0 || (u16(d, 2) != 1 && u16(d, 2) != 2)) {
        error = "not a cursor or icon file";
        return std::nullopt;
    }
    const bool is_cursor = u16(d, 2) == 2;
    const size_t count = u16(d, 4);
    if (count == 0 || d.size() < 6 + count * 16) {
        error = "cursor file has no pictures";
        return std::nullopt;
    }
    // The largest picture, then the deepest colour.
    size_t best = 0;
    int best_area = -1, best_bits = -1;
    for (size_t i = 0; i < count; ++i) {
        const size_t e = 6 + i * 16;
        const int w = d[e] ? d[e] : 256, h = d[e + 1] ? d[e + 1] : 256;
        const uint32_t offset = u32(d, e + 12);
        const int bits = offset + 16 <= d.size() && u32(d, offset) >= 40 ? u16(d, offset + 14) : 32;
        if (w * h > best_area || (w * h == best_area && bits > best_bits)) {
            best = i, best_area = w * h, best_bits = bits;
        }
    }
    const size_t e = 6 + best * 16;
    const uint32_t size = u32(d, e + 8), offset = u32(d, e + 12);
    if (offset >= d.size() || size > d.size() - offset) {
        error = "cursor picture lies outside the file";
        return std::nullopt;
    }
    const std::span<const uint8_t> pic = d.subspan(offset, size);
    std::optional<CursorFrame> f;
    if (pic.size() >= 8 && pic[0] == 0x89 && pic[1] == 'P' && pic[2] == 'N' && pic[3] == 'G') {
        auto img = decode_image(pic, error);
        if (!img) return std::nullopt;
        f = CursorFrame{img->width, img->height, 0, 0, std::move(img->rgba)};
    } else {
        f = decode_dib(pic, error);
        if (!f) return std::nullopt;
    }
    if (is_cursor) {
        f->hot_x = std::clamp<int>(u16(d, e + 4), 0, f->width - 1);
        f->hot_y = std::clamp<int>(u16(d, e + 6), 0, f->height - 1);
    }
    return f;
}

std::optional<CursorImage> decode_cursor(std::span<const uint8_t> d, std::string& error)
{
    CursorImage out;
    if (!(d.size() >= 12 && std::memcmp(d.data(), "RIFF", 4) == 0 && std::memcmp(d.data() + 8, "ACON", 4) == 0)) {
        auto f = decode_cur(d, error);
        if (!f) return std::nullopt;
        out.frames.push_back(std::move(*f));
        return out;
    }

    // An animated cursor: RIFF "ACON" with "anih" (counts and the default
    // rate, in 1/60 s), optional "rate" and "seq " lists, and the pictures as
    // "icon" chunks in a "LIST" "fram".
    uint32_t frame_count = 0, step_count = 0, default_rate = 6;
    std::vector<uint32_t> rates, seq;
    const size_t end = std::min<size_t>(d.size(), static_cast<size_t>(u32(d, 4)) + 8);
    size_t at = 12;
    while (at + 8 <= end) {
        const std::string_view id(reinterpret_cast<const char*>(d.data() + at), 4);
        const size_t size = u32(d, at + 4);
        const size_t body = at + 8;
        if (body + size > end) break;
        if (id == "anih" && size >= 36) {
            frame_count = u32(d, body + 4);
            step_count = u32(d, body + 8);
            default_rate = u32(d, body + 28);
        } else if (id == "rate") {
            for (size_t i = 0; i + 4 <= size; i += 4) rates.push_back(u32(d, body + i));
        } else if (id == "seq ") {
            for (size_t i = 0; i + 4 <= size; i += 4) seq.push_back(u32(d, body + i));
        } else if (id == "LIST" && size >= 4 && std::memcmp(d.data() + body, "fram", 4) == 0) {
            size_t sub = body + 4;
            while (sub + 8 <= body + size) {
                const size_t sub_size = u32(d, sub + 4);
                if (sub + 8 + sub_size > body + size) break;
                if (std::memcmp(d.data() + sub, "icon", 4) == 0) {
                    std::string frame_error;
                    if (auto f = decode_cur(d.subspan(sub + 8, sub_size), frame_error)) out.frames.push_back(std::move(*f));
                    else error = frame_error;
                }
                sub += 8 + sub_size + (sub_size & 1);
            }
        }
        at = body + size + (size & 1);
    }
    if (out.frames.empty()) {
        if (error.empty()) error = "animated cursor has no frames";
        return std::nullopt;
    }
    (void)frame_count;
    if (step_count == 0) step_count = static_cast<uint32_t>(seq.empty() ? out.frames.size() : seq.size());
    for (uint32_t i = 0; i < step_count; ++i) {
        const size_t frame = i < seq.size() ? seq[i] : i;
        if (frame >= out.frames.size()) continue;
        const uint32_t jiffies = i < rates.size() ? rates[i] : default_rate;
        out.steps.push_back({frame, std::max<uint32_t>(jiffies, 1) / 60.0});
    }
    return out;
}

} // namespace genie
