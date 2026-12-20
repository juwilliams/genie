#include "content/lot_openings.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <string>

namespace genie {
namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool contains(std::string_view haystack, std::string_view needle) { return lower(haystack).find(needle) != std::string::npos; }

struct P3 {
    float x, y, z;
};

uint32_t read_u32(const std::vector<uint8_t>& d, size_t at)
{
    uint32_t v = 0;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}

} // namespace

std::optional<std::unordered_set<uint32_t>> live_object_ids(const DbpfPackage& package)
{
    const DbpfEntry* entry = nullptr;
    for (const auto& e : package.entries()) {
        if (e.key.type == type_ids::LotObjectManager && e.key.instance == 1) entry = &e;
    }
    if (!entry) return std::nullopt;
    std::string error;
    auto data = package.read(*entry, error);
    // 64-byte name, then a header whose type id sits at 72; the count follows,
    // then (id, u32) pairs.
    if (!data || data->size() < 80 || read_u32(*data, 72) != type_ids::LotObjectManager) return std::nullopt;
    const uint32_t count = read_u32(*data, 76);
    std::unordered_set<uint32_t> ids;
    for (uint32_t i = 0; i < count && 84 + static_cast<size_t>(i) * 8 <= data->size(); ++i) ids.insert(read_u32(*data, 80 + static_cast<size_t>(i) * 8));
    return ids;
}

bool is_gate_name(std::string_view resource) { return contains(resource, "gate"); }

// Gates are rigged like doors (a "door" skeleton with r_door_rot, and l_door_rot
// on two-tile ones), so the door's own open/close animations swing them too.
bool swings_open(std::string_view resource) { return lower(resource).starts_with("door") || is_gate_name(resource); }

bool is_opening_name(std::string_view resource)
{
    const std::string n = lower(resource);
    // Arched doors and windows are named "door...Arch" and "window...Arch";
    // other objects with "arch" in their name (a wedding arch) aren't openings.
    return n.starts_with("door") || n.starts_with("window") || is_gate_name(resource);
}

float object_yaw(const LotObject& object) { return 2 * std::atan2(object.rotation[2], object.rotation[3]); }

std::optional<OpeningShape> measure_opening(const Model& model, bool is_door)
{
    // The core fills the hole: a door's leaf, a window's panes and glass. (Glass
    // in a door's frame is side lights, not the leaf.)
    auto is_core = [&](const ModelMesh& m) {
        return (!is_door && contains(m.part, "glass")) || contains(m.geometry, "_door_") || contains(m.geometry, "pane");
    };
    auto vertex = [](const ModelMesh& m, uint32_t i) { return P3{m.vertices[i * 8], m.vertices[i * 8 + 1], m.vertices[i * 8 + 2]}; };
    // Only vertices the triangles use.
    // Shadow decals spread over the wall around the object; they don't count.
    auto is_shadow = [](const ModelMesh& m) { return contains(m.part, "shadow"); };
    std::vector<P3> all, core;
    for (const ModelMesh& m : model.meshes) {
        if (is_shadow(m)) continue;
        std::vector<bool> used(m.vertices.size() / 8, false);
        for (uint32_t i : m.indices) {
            if (i < used.size() && !used[i]) {
                used[i] = true;
                all.push_back(vertex(m, i));
                if (is_core(m)) core.push_back(vertex(m, i));
            }
        }
    }
    if (all.empty()) return std::nullopt;

    std::optional<OpeningShape> result;
    for (float angle : {0.0f, std::numbers::pi_v<float> / 4, -std::numbers::pi_v<float> / 4}) {
        const float s = std::sin(-angle), c = std::cos(-angle);
        auto turn = [&](P3 p) { return P3{p.x * c - p.y * s, p.x * s + p.y * c, p.z}; };
        P3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (const P3& p : all) {
            const P3 t = turn(p);
            mn = {std::min(mn.x, t.x), std::min(mn.y, t.y), std::min(mn.z, t.z)};
            mx = {std::max(mx.x, t.x), std::max(mx.y, t.y), std::max(mx.z, t.z)};
        }
        if (result && mx.y - mn.y >= result->max[1] - result->min[1] - 0.01f) continue;

        // Face-on height to sample around: the core's middle, else the box's.
        float middle = (mn.z + mx.z) / 2;
        if (!core.empty()) {
            float lo = 1e30f, hi = -1e30f;
            for (const P3& p : core) {
                lo = std::min(lo, p.z);
                hi = std::max(hi, p.z);
            }
            middle = (lo + hi) / 2;
        }

        // Every triangle seen face-on, except shutters: they hang on the wall
        // beside the window and their hooks would open holes beside it.
        std::vector<std::array<P3, 3>> tris;
        for (const ModelMesh& m : model.meshes) {
            if (contains(m.part, "shutter") || is_shadow(m)) continue;
            const uint32_t n = static_cast<uint32_t>(m.vertices.size() / 8);
            for (size_t k = 0; k + 2 < m.indices.size(); k += 3) {
                if (m.indices[k] >= n || m.indices[k + 1] >= n || m.indices[k + 2] >= n) continue;
                tris.push_back({turn(vertex(m, m.indices[k])), turn(vertex(m, m.indices[k + 1])), turn(vertex(m, m.indices[k + 2]))});
            }
        }

        const int columns = std::clamp(static_cast<int>(std::ceil((mx.x - mn.x) / 0.03f)), 4, 200);
        OpeningShape shape;
        shape.min[0] = mn.x;
        shape.min[1] = mn.y;
        shape.min[2] = mn.z;
        shape.max[0] = mx.x;
        shape.max[1] = mx.y;
        shape.max[2] = mx.z;
        shape.angle = angle;
        shape.tops.assign(static_cast<size_t>(columns), kNaN);
        shape.bottoms.assign(static_cast<size_t>(columns), kNaN);
        std::vector<float> inner_tops(static_cast<size_t>(columns), kNaN);
        std::vector<bool> inner_middle(static_cast<size_t>(columns), false);

        for (int i = 0; i < columns; ++i) {
            const float xc = mn.x + (mx.x - mn.x) * (static_cast<float>(i) + 0.5f) / static_cast<float>(columns);
            std::vector<std::pair<float, float>> spans;
            for (const auto& t : tris) {
                float lo = kNaN, hi = kNaN;
                for (int e = 0; e < 3; ++e) {
                    const P3& p = t[e];
                    const P3& q = t[(e + 1) % 3];
                    if ((p.x - xc) * (q.x - xc) > 0 || std::abs(q.x - p.x) < 1e-6f) continue;
                    const float z = p.z + (q.z - p.z) * (xc - p.x) / (q.x - p.x);
                    if (std::isnan(hi) || z > hi) hi = z;
                    if (std::isnan(lo) || z < lo) lo = z;
                }
                if (!std::isnan(lo)) spans.emplace_back(lo, hi);
            }
            if (spans.empty()) continue;
            const size_t col = static_cast<size_t>(i);
            if (core.empty()) {
                // An empty archway opens over the whole height its frame spans.
                float top = kNaN;
                bool at_middle = false;
                for (const auto& [lo, hi] : spans) {
                    if (std::isnan(top) || hi > top) top = hi;
                    if (lo <= middle && hi >= middle) at_middle = true;
                }
                inner_tops[col] = top;
                inner_middle[col] = at_middle;
                continue;
            }
            // Merge touching spans and keep the one around the middle: heads and
            // sills reach past the jambs, and the gap between them stays wall.
            std::sort(spans.begin(), spans.end());
            std::vector<std::pair<float, float>> merged;
            for (const auto& sp : spans) {
                if (!merged.empty() && sp.first <= merged.back().second + 0.02f) merged.back().second = std::max(merged.back().second, sp.second);
                else merged.push_back(sp);
            }
            for (const auto& [lo, hi] : merged) {
                if (lo <= middle && hi >= middle) {
                    shape.tops[col] = hi;
                    shape.bottoms[col] = lo;
                    break;
                }
            }
        }
        if (core.empty()) {
            // Between the posts (where the frame crosses its middle height), up to the frame's top.
            int first = -1, last = -1;
            for (int i = 0; i < columns; ++i) {
                if (inner_middle[static_cast<size_t>(i)]) {
                    if (first < 0) first = i;
                    last = i;
                }
            }
            for (int i = 0; i < columns; ++i) {
                const size_t col = static_cast<size_t>(i);
                const bool inside = first >= 0 ? i > first && i < last : !std::isnan(inner_tops[col]);
                if (inside && !std::isnan(inner_tops[col])) {
                    shape.tops[col] = inner_tops[col];
                    shape.bottoms[col] = mn.z;
                }
            }
        }
        result = std::move(shape);
    }
    return result;
}

void add_openings(const LotObject& object, size_t owner, const OpeningShape& shape, std::vector<WallOpening>& out)
{
    if (shape.max[0] - shape.min[0] < 0.3f || shape.max[2] - shape.min[2] < 0.3f) return;
    // Objects at the lot's corner are in inventory or held by another object.
    if (std::abs(object.position[0]) < 0.01f && std::abs(object.position[1]) < 0.01f) return;
    const float yaw = object_yaw(object) + shape.angle;
    const float s = std::sin(yaw), c = std::cos(yaw);
    // Doors and windows hang on the wall at the edge of their tile: half a tile
    // out when straight, through the tile's centre when diagonal.
    const float wall_y = std::abs(shape.angle) < 0.01f ? -0.5f : 0.0f;
    const bool door = shape.min[2] < 0.15f;
    const float px = object.position[0], py = object.position[1], pz = object.position[2];

    const size_t columns = shape.tops.size();
    auto x_at = [&](size_t i) { return shape.min[0] + (shape.max[0] - shape.min[0]) * static_cast<float>(i) / static_cast<float>(columns); };
    // Runs of columns with the same top and bottom become one rectangle each.
    size_t start = SIZE_MAX;
    for (size_t i = 0; i <= columns; ++i) {
        const bool open = i < columns && !std::isnan(shape.tops[i]);
        if (start != SIZE_MAX &&
            (!open || std::abs(shape.tops[i] - shape.tops[start]) > 0.01f || std::abs(shape.bottoms[i] - shape.bottoms[start]) > 0.01f)) {
            float top = 1e30f, bottom = -1e30f;
            for (size_t k = start; k < i; ++k) {
                top = std::min(top, shape.tops[k]);
                bottom = std::max(bottom, shape.bottoms[k]);
            }
            const float x0 = x_at(start), x1 = x_at(i);
            WallOpening o;
            o.a[0] = px + x0 * c - wall_y * s;
            o.a[1] = py + x0 * s + wall_y * c;
            o.b[0] = px + x1 * c - wall_y * s;
            o.b[1] = py + x1 * s + wall_y * c;
            o.z0 = door ? pz - 0.01f : pz + bottom;
            o.z1 = pz + top;
            o.edge_a = start == 0 || std::isnan(shape.tops[start - 1]);
            o.edge_b = !open || i == columns;
            o.owner = owner;
            out.push_back(o);
            start = SIZE_MAX;
        }
        if (open && start == SIZE_MAX) start = i;
    }
}

WallOpening opening_extent(const std::vector<const WallOpening*>& pieces)
{
    WallOpening out = *pieces.front();
    float dx = out.b[0] - out.a[0], dy = out.b[1] - out.a[1];
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-3f) dx = 1, dy = 0;
    else dx /= len, dy /= len;
    const float ox = out.a[0], oy = out.a[1];
    float lo = 1e30f, hi = -1e30f;
    for (const WallOpening* p : pieces) {
        for (const float* q : {p->a, p->b}) {
            const float t = (q[0] - ox) * dx + (q[1] - oy) * dy;
            if (t < lo) lo = t, out.a[0] = q[0], out.a[1] = q[1];
            if (t > hi) hi = t, out.b[0] = q[0], out.b[1] = q[1];
        }
        out.z0 = std::min(out.z0, p->z0);
        out.z1 = std::max(out.z1, p->z1);
    }
    return out;
}

bool openings_overlap(const WallOpening& a, const WallOpening& b)
{
    float dx = b.b[0] - b.a[0], dy = b.b[1] - b.a[1];
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-3f) return false;
    dx /= len;
    dy /= len;
    const float nx = dy, ny = -dx;
    auto along = [&](const float* p) { return (p[0] - b.a[0]) * dx + (p[1] - b.a[1]) * dy; };
    auto across = [&](const float* p) { return (p[0] - b.a[0]) * nx + (p[1] - b.a[1]) * ny; };
    if (std::abs(across(a.a)) > 0.1f || std::abs(across(a.b)) > 0.1f) return false;
    const float a0 = along(a.a), a1 = along(a.b), b1 = len;
    const float overlap = std::min(std::max(a0, a1), b1) - std::max(std::min(a0, a1), 0.0f);
    // Neighbouring windows' trims touch; a replaced window covers most of its replacement.
    const float narrower = std::min(std::abs(a1 - a0), b1);
    return overlap > 0.6f * narrower && std::min(a.z1, b.z1) - std::max(a.z0, b.z0) > 0.1f;
}

} // namespace genie
