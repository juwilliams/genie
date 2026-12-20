#include "content/empty_lots.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace genie {

namespace {

// The templates the game ships (TSData/Res/LotTemplates), in tiles: x back
// from the street, y along it. Community lots have the same sizes.
constexpr std::pair<int, int> kTemplates[] = {
    {30, 30}, {40, 30}, {40, 40}, {40, 50}, {50, 30}, {50, 40}, {50, 50}, {60, 30}, {60, 40}, {60, 50}};

} // namespace

std::optional<EmptyLotShape> empty_lot_shape(int a, int b)
{
    if (a <= 0 || b <= 0) return std::nullopt;
    // "Small Lot (3x2)": three cells along the street and two back from it,
    // with the street itself in front (the lot's first ten tiles are its
    // road and sidewalks). Each of the bin's sizes has a template exactly so.
    const EmptyLotShape shape{b + 1, a, (b + 1) * 10, a * 10};
    for (const auto& [x, y] : kTemplates) {
        if (x == shape.template_x && y == shape.template_y) return shape;
    }
    return std::nullopt;
}

std::string lot_template_file(const EmptyLotShape& shape, bool community)
{
    return std::format("{}LotTemplate{}x{}.package", community ? "Community" : "", shape.template_x, shape.template_y);
}

void cut_lot_architecture(LotArchitecture& arch, int tiles_x)
{
    // Arrays run level by level, x by x, with y innermost: the first x rows
    // of each level are kept.
    auto cut = [](Array3D& a, int width) {
        if (a.width <= width || width <= 0) return;
        const size_t row = static_cast<size_t>(a.height) * a.element_size;
        std::vector<uint8_t> out;
        out.reserve(static_cast<size_t>(a.depth) * width * row);
        for (int level = 0; level < a.depth; ++level) {
            const auto start = a.data.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(level) * a.width * row);
            out.insert(out.end(), start, start + static_cast<std::ptrdiff_t>(static_cast<size_t>(width) * row));
        }
        a.data = std::move(out);
        a.width = width;
    };
    cut(arch.floor_patterns, tiles_x);
    cut(arch.elevation, tiles_x + 1); // heights are per tile corner
}

LotSite site_empty_lot(const LotSiteMap& map, const EmptyLotShape& shape, float cx, float cy)
{
    LotSite best;
    int best_road = std::numeric_limits<int>::min();
    for (int edge = 0; edge < 4; ++edge) {
        LotSite s;
        s.front_edge = edge;
        // Fronting -x or +x the lot runs back along x; else along y.
        const bool along_x = edge == 0 || edge == 2;
        s.size_x = along_x ? shape.deep : shape.wide;
        s.size_y = along_x ? shape.wide : shape.deep;
        s.x = static_cast<int>(std::lround(cx - s.size_x / 2.0f));
        s.y = static_cast<int>(std::lround(cy - s.size_y / 2.0f));
        // The street under its front row (the lot's own road), less any
        // street further in, which it mustn't cover.
        int road = 0;
        for (int y = s.y; y < s.y + s.size_y; ++y) {
            for (int x = s.x; x < s.x + s.size_x; ++x) {
                bool front = false;
                switch (edge) {
                case 0: front = x == s.x; break;
                case 1: front = y == s.y + s.size_y - 1; break;
                case 2: front = x == s.x + s.size_x - 1; break;
                default: front = y == s.y; break;
                }
                if (map.roads.contains({x, y})) road += front ? 1 : -1;
            }
        }
        if (road > best_road) {
            best_road = road;
            best = s;
        }
    }
    LotSite& s = best;
    using P = LotSite::Problem;
    if (s.x < 1 || s.y < 1 || s.x + s.size_x > map.cells_x - 1 || s.y + s.size_y > map.cells_y - 1) {
        s.problem = P::OffMap;
        return s;
    }
    // The lot's front row is the street it comes with: it must lie on the
    // neighborhood's street, all along; the rest of it must be clear.
    auto in_front_row = [&](int x, int y) {
        switch (s.front_edge) {
        case 0: return x == s.x;
        case 1: return y == s.y + s.size_y - 1;
        case 2: return x == s.x + s.size_x - 1;
        default: return y == s.y;
        }
    };
    float lo = 1e30f, hi = -1e30f, sum = 0;
    int corners = 0;
    for (int y = s.y; y <= s.y + s.size_y; ++y) {
        for (int x = s.x; x <= s.x + s.size_x; ++x) {
            const float h = map.height(x, y);
            lo = std::min(lo, h);
            hi = std::max(hi, h);
            // Corners of the front row: the lot is laid level with its
            // street, so the road it joins stays unbroken.
            const bool street = (s.front_edge == 0 && x <= s.x + 1) ||
                                (s.front_edge == 1 && y >= s.y + s.size_y - 1) ||
                                (s.front_edge == 2 && x >= s.x + s.size_x - 1) ||
                                (s.front_edge == 3 && y <= s.y + 1);
            if (street) {
                sum += h;
                ++corners;
            }
        }
    }
    // Laid level at its street's height (the ground round it is brought
    // to meet it).
    s.height = sum / static_cast<float>(corners);
    for (int y = s.y; y < s.y + s.size_y && s.problem == P::None; ++y) {
        for (int x = s.x; x < s.x + s.size_x; ++x) {
            const bool road = map.roads.contains({x, y});
            if (map.taken.contains({x, y}) || (road && !in_front_row(x, y))) {
                s.problem = P::Overlaps;
                break;
            }
            if (!road && in_front_row(x, y)) s.problem = P::NoRoad;
        }
    }
    if (s.problem == P::None && lo <= map.sea_level) s.problem = P::Water;
    if (s.problem == P::None && hi - lo > kMaxLotSlope) s.problem = P::Steep;
    s.ok = s.problem == P::None;
    return s;
}

} // namespace genie
