#include "content/lot_fences.h"

#include "content/binary_reader.h"
#include "content/property_set.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {

namespace {

constexpr uint32_t kLocalGroup = 0xFFFFFFFF;
// A rail model spans 0..1 along X; the diagonal one spans a tile's diagonal.
constexpr float kRailSpan = 1.0f;
constexpr float kDiagonalSpan = 1.41421356f;

float corner_height(const Array3D& elev, int level, float x, float y)
{
    const int cx = std::clamp(static_cast<int>(std::lround(x)), 0, elev.width - 1);
    const int cy = std::clamp(static_cast<int>(std::lround(y)), 0, elev.height - 1);
    return elev.f32(level, cx, cy);
}

} // namespace

std::unordered_map<uint32_t, FenceStyle> load_fence_styles(const ResourceIndex& index)
{
    std::unordered_map<uint32_t, FenceStyle> out;
    for (const ResourceKey& key : index.keys_of_type(type_ids::CatalogFence)) {
        std::string error;
        auto data = index.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        const auto guid = props->get_u32("guid");
        if (!guid || !type || *type != "fence") continue;
        FenceStyle style;
        if (const std::string* s = props->get("rail")) style.rail = *s;
        if (const std::string* s = props->get("diagrail")) style.diagonal_rail = *s;
        if (const std::string* s = props->get("post")) style.post = *s;
        out[*guid] = std::move(style);
    }
    return out;
}

std::optional<std::vector<FencePost>> FencePost::parse_all(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    r.skip(64);
    const uint32_t id = r.u32();
    r.u32(); // version
    const uint8_t name_length = r.u8();
    r.skip(name_length);
    const int32_t count = r.i32();
    if (!r.ok() || id != type_ids::LotFencePosts) {
        error = "resource is not a fence post layer";
        return std::nullopt;
    }
    if (count < 0 || static_cast<size_t>(count) * 16 > r.remaining()) {
        error = "fence post layer is truncated";
        return std::nullopt;
    }
    std::vector<FencePost> posts(static_cast<size_t>(count));
    for (FencePost& p : posts) {
        p.level = r.i32();
        p.x = r.f32();
        p.y = r.f32();
        p.guid = r.u32();
    }
    return posts;
}

std::vector<FencePost> load_fence_posts(const DbpfPackage& package)
{
    const DbpfEntry* entry = package.find(ResourceKey{type_ids::LotFencePosts, kLocalGroup, lot_instances::FencePosts, 0});
    if (!entry) return {};
    std::string error;
    auto data = package.read(*entry, error);
    auto posts = data ? FencePost::parse_all(*data, error) : std::nullopt;
    return posts ? std::move(*posts) : std::vector<FencePost>{};
}

std::vector<FencePiece> build_fences(const LotArchitecture& arch, const std::vector<FencePost>& posts,
    const std::unordered_map<uint32_t, FenceStyle>& styles, const std::vector<FenceGap>& gaps)
{
    std::vector<FencePiece> out;
    const Array3D& elev = arch.elevation;
    const WallGraph& graph = arch.wall_graph;
    std::unordered_map<int32_t, const WallGraph::Position*> positions;
    for (const auto& p : graph.positions) positions[p.id] = &p;

    for (const WallGraph::Line& line : graph.lines) {
        auto layer = arch.wall_layer.walls.find(line.layer);
        if (layer == arch.wall_layer.walls.end() || static_cast<uint32_t>(layer->second.type) <= 255) continue;
        auto style = styles.find(static_cast<uint32_t>(layer->second.type));
        auto from_it = positions.find(line.from);
        auto to_it = positions.find(line.to);
        if (style == styles.end() || from_it == positions.end() || to_it == positions.end()) continue;
        const WallGraph::Position& from = *from_it->second;
        const WallGraph::Position& to = *to_it->second;
        const int level = from.level - arch.base_floor;
        if (level < 0 || level >= elev.depth) continue;

        const float dx = to.x - from.x, dy = to.y - from.y;
        const float length = std::hypot(dx, dy);
        if (length < 1e-4f) continue;
        const bool diagonal = length > 1.1f && !style->second.diagonal_rail.empty();
        const std::string& model = diagonal ? style->second.diagonal_rail : style->second.rail;
        if (model.empty()) continue;
        const float span = diagonal ? kDiagonalSpan : kRailSpan;
        const float z0 = corner_height(elev, level, from.x, from.y);
        const float dz = corner_height(elev, level, to.x, to.y) - z0;
        const float mx = (from.x + to.x) / 2, my = (from.y + to.y) / 2, mz = z0 + dz / 2;
        if (std::any_of(gaps.begin(), gaps.end(), [&](const FenceGap& g) {
                return std::abs(g.x - mx) < 0.1f && std::abs(g.y - my) < 0.1f && std::abs(g.z - mz) < 1.5f;
            })) {
            continue;
        }

        // The model's X runs from `from` to `to` (rising with the ground),
        // its Y across the line and its Z stays upright.
        FencePiece piece;
        piece.model = model;
        float* m = piece.transform;
        m[0] = dx / span, m[1] = dy / span, m[2] = dz / span, m[3] = 0;
        m[4] = -dy / length, m[5] = dx / length, m[6] = 0, m[7] = 0;
        m[8] = 0, m[9] = 0, m[10] = 1, m[11] = 0;
        m[12] = from.x, m[13] = from.y, m[14] = z0, m[15] = 1;
        out.push_back(std::move(piece));
    }

    for (const FencePost& post : posts) {
        auto style = styles.find(post.guid);
        if (style == styles.end() || style->second.post.empty()) continue;
        const int level = post.level - arch.base_floor;
        if (level < 0 || level >= elev.depth) continue;
        FencePiece piece;
        piece.model = style->second.post;
        piece.transform[12] = post.x;
        piece.transform[13] = post.y;
        piece.transform[14] = corner_height(elev, level, post.x, post.y);
        out.push_back(std::move(piece));
    }
    return out;
}

} // namespace genie
