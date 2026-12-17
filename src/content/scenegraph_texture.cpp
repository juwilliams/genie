#include "content/scenegraph_texture.h"

#include "content/binary_reader.h"
#include "content/dxt.h"

#include <algorithm>
#include <format>

namespace genie {
namespace {

constexpr uint32_t kRcolMark = 0xFFFF0001;

// 7-bit variable-length prefixed string.
std::string var_string(BinaryReader& r)
{
    uint32_t len = 0;
    int shift = 0;
    while (r.ok()) {
        const uint8_t b = r.u8();
        len |= static_cast<uint32_t>(b & 0x7F) << shift;
        shift += 7;
        if (!(b & 0x80) || shift > 28) break;
    }
    if (len > r.remaining()) {
        r.skip(r.remaining() + 1);
        return {};
    }
    return r.fixed_string(len);
}

// Bytes for one mip of the given format/size, or 0 if unknown.
size_t mip_bytes(TextureFormat f, int w, int h)
{
    switch (f) {
    case TextureFormat::DXT1: return dxt::dxt_size(w, h, 8);
    case TextureFormat::DXT3:
    case TextureFormat::DXT5: return dxt::dxt_size(w, h, 16);
    case TextureFormat::RGBA32: return static_cast<size_t>(w) * h * 4;
    case TextureFormat::BGR24:
    case TextureFormat::BGR24b: return static_cast<size_t>(w) * h * 3;
    case TextureFormat::Alpha8:
    case TextureFormat::Luminance8: return static_cast<size_t>(w) * h;
    case TextureFormat::Luminance16: return static_cast<size_t>(w) * h * 2;
    }
    return 0;
}

} // namespace

std::optional<ScenegraphTexture> ScenegraphTexture::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (r.u32() != kRcolMark) {
        error = "not a scenegraph resource (bad RCOL mark)";
        return std::nullopt;
    }
    const uint32_t links = r.u32();
    if (links > 4096) {
        error = "implausible RCOL link count";
        return std::nullopt;
    }
    r.skip(static_cast<size_t>(links) * 16);
    const uint32_t blocks = r.u32();
    if (blocks != 1) {
        error = std::format("TXTR has {} blocks, expected 1", blocks);
        return std::nullopt;
    }
    const uint32_t block_type = r.u32();
    if (block_type != type_ids::ScenegraphTexture) {
        error = std::format("TXTR block type 0x{:08X} is not cImageData", block_type);
        return std::nullopt;
    }

    // Block header: type info (name, id, version), then cSGResource (type info + name).
    var_string(r);
    r.u32();
    const uint32_t version = r.u32();
    var_string(r);
    r.u32();
    r.u32();
    ScenegraphTexture t;
    t.name = var_string(r);

    t.width = r.i32();
    t.height = r.i32();
    t.format = static_cast<TextureFormat>(r.u32());
    const uint32_t mip_levels = r.u32();
    r.f32();
    const uint32_t sub_images = r.u32();
    const uint32_t selected = r.u32();
    if (version > 6) var_string(r);
    if (!r.ok() || t.width <= 0 || t.height <= 0 || t.width > 8192 || t.height > 8192 || mip_levels > 16 || sub_images == 0 || sub_images > 64) {
        error = "cImageData header is invalid";
        return std::nullopt;
    }

    for (uint32_t s = 0; s < sub_images; ++s) {
        std::vector<std::vector<uint8_t>> mips;
        std::vector<std::string> lifos;
        const uint32_t count = version >= 9 ? r.u32() : mip_levels;
        if (count > 16) {
            error = "too many mips";
            return std::nullopt;
        }
        for (uint32_t m = 0; m < count && r.ok(); ++m) {
            const bool lifo = version >= 9 ? r.u8() != 0 : false;
            if (lifo) {
                lifos.push_back(var_string(r));
                mips.emplace_back();
                continue;
            }
            lifos.emplace_back();
            const uint32_t size = r.u32();
            if (size > r.remaining()) {
                error = "mip data truncated";
                return std::nullopt;
            }
            std::vector<uint8_t> bytes(size);
            for (auto& b : bytes) b = r.u8();
            mips.push_back(std::move(bytes));
        }
        if (version > 6) r.u32(); // representative color
        if (version > 7) r.f32(); // bump scale
        if (s == selected || (s == 0 && selected >= sub_images)) {
            t.mips = std::move(mips);
            t.lifo_names = std::move(lifos);
        }
    }
    if (!r.ok()) {
        error = "cImageData truncated";
        return std::nullopt;
    }
    return t;
}

std::optional<ScenegraphLifo> ScenegraphLifo::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    if (r.u32() != kRcolMark) {
        error = "LIFO: bad RCOL mark";
        return std::nullopt;
    }
    const uint32_t links = r.u32();
    if (links > 4096) {
        error = "LIFO: implausible link count";
        return std::nullopt;
    }
    r.skip(static_cast<size_t>(links) * 16);
    if (r.u32() != 1 || r.u32() != type_ids::ScenegraphLifo) {
        error = "LIFO: expected a single cLevelInfo block";
        return std::nullopt;
    }
    var_string(r);
    r.u32();
    r.u32();
    var_string(r);
    r.u32();
    r.u32();
    var_string(r);
    ScenegraphLifo l;
    l.width = r.i32();
    l.height = r.i32();
    r.u32(); // z level
    const uint32_t size = r.u32();
    if (!r.ok() || size > r.remaining() || l.width <= 0 || l.height <= 0) {
        error = "LIFO: header invalid or data truncated";
        return std::nullopt;
    }
    l.data.resize(size);
    for (auto& b : l.data) b = r.u8();
    return l;
}

bool ScenegraphTexture::decode_largest(std::vector<uint8_t>& rgba, int& w, int& h, std::string& error,
    const LifoResolver& resolver) const
{
    // Resolve external mips first so they compete on size with embedded ones.
    std::vector<std::vector<uint8_t>> external;
    if (resolver) {
        for (const auto& name : lifo_names) {
            if (name.empty()) continue;
            if (auto bytes = resolver(name)) {
                std::string lerr;
                if (auto lifo = ScenegraphLifo::parse(*bytes, lerr)) external.push_back(std::move(lifo->data));
            }
        }
    }
    // Pick the biggest mip that fits a known size. Mips are stored smallest
    // first, so when several are the same size (the tiny levels of a DXT
    // texture are all one 4x4 block) the last one is the largest.
    const std::vector<uint8_t>* best = nullptr;
    for (int level = 0; level < 16 && !best; ++level) {
        const int lw = std::max(1, width >> level), lh = std::max(1, height >> level);
        const size_t need = mip_bytes(format, lw, lh);
        const std::vector<std::vector<uint8_t>>* lists[] = {&external, &mips};
        for (const auto* list : lists) {
            if (best) break;
            for (const auto& m : *list) {
                if (!m.empty() && need && m.size() == need) {
                    best = &m;
                    w = lw;
                    h = lh;
                }
            }
        }
    }
    if (!best) {
        error = std::format("no decodable mip in '{}' (format {})", name, static_cast<uint32_t>(format));
        return false;
    }
    const auto& d = *best;
    switch (format) {
    case TextureFormat::DXT1: return dxt::decode_dxt1(d, w, h, rgba);
    case TextureFormat::DXT3: return dxt::decode_dxt3(d, w, h, rgba);
    case TextureFormat::DXT5: return dxt::decode_dxt5(d, w, h, rgba);
    default: break;
    }
    rgba.resize(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
        uint8_t* o = &rgba[i * 4];
        switch (format) {
        case TextureFormat::RGBA32: o[0] = d[i * 4 + 2]; o[1] = d[i * 4 + 1]; o[2] = d[i * 4 + 0]; o[3] = d[i * 4 + 3]; break;
        case TextureFormat::BGR24:
        case TextureFormat::BGR24b: o[0] = d[i * 3 + 2]; o[1] = d[i * 3 + 1]; o[2] = d[i * 3 + 0]; o[3] = 255; break;
        case TextureFormat::Alpha8: o[0] = o[1] = o[2] = 255; o[3] = d[i]; break;
        case TextureFormat::Luminance8: o[0] = o[1] = o[2] = d[i]; o[3] = 255; break;
        case TextureFormat::Luminance16: o[0] = o[1] = o[2] = d[i * 2 + 1]; o[3] = 255; break;
        default: break;
        }
    }
    return true;
}

} // namespace genie
