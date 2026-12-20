#include "test_framework.h"

#include "content/empty_lots.h"

#include <cstring>

using namespace genie;

namespace {

// A flat neighborhood `n` cells a side at height 10, with a street along row `street`.
LotSiteMap flat_map(int n, int street)
{
    LotSiteMap map;
    map.cells_x = map.cells_y = n;
    map.heights.assign(static_cast<size_t>(n + 1) * (n + 1), 10.0f);
    map.sea_level = 2;
    for (int x = 0; x < n; ++x) map.roads.insert({x, street});
    return map;
}

} // namespace

TEST_CASE("empty lots: each of the bin's sizes is a template the game ships, street and all")
{
    const std::pair<int, int> sizes[] = {{3, 2}, {3, 3}, {4, 3}, {3, 4}, {5, 3}, {3, 5}, {4, 4}, {5, 4}, {4, 5}, {5, 5}};
    for (auto [a, b] : sizes) {
        const auto s = empty_lot_shape(a, b);
        CHECK(s.has_value());
        if (!s) continue;
        CHECK(s->wide == a);
        CHECK(s->deep == b + 1); // the street in front
        CHECK((s->template_x == s->deep * 10 && s->template_y == s->wide * 10));
    }
    const auto small = empty_lot_shape(3, 2);
    CHECK(lot_template_file(*small, false) == "LotTemplate30x30.package");
    CHECK(lot_template_file(*empty_lot_shape(4, 3), true) == "CommunityLotTemplate40x40.package");
    CHECK(lot_template_file(*empty_lot_shape(3, 5), false) == "LotTemplate60x30.package");
    CHECK(!empty_lot_shape(2, 2).has_value());
}

TEST_CASE("empty lots: a template is cut short at the back, keeping its front")
{
    LotArchitecture arch;
    arch.elevation.width = 31;
    arch.elevation.height = 31;
    arch.elevation.depth = 1;
    arch.elevation.element_size = 4;
    arch.elevation.data.resize(31 * 31 * 4);
    for (int x = 0; x < 31; ++x) {
        for (int y = 0; y < 31; ++y) {
            const float v = static_cast<float>(x * 100 + y);
            std::memcpy(arch.elevation.data.data() + (static_cast<size_t>(x) * 31 + y) * 4, &v, 4);
        }
    }
    arch.floor_patterns.width = 30;
    arch.floor_patterns.height = 30;
    arch.floor_patterns.depth = 1;
    arch.floor_patterns.element_size = 8;
    arch.floor_patterns.data.resize(30 * 30 * 8);
    cut_lot_architecture(arch, 20);
    CHECK(arch.elevation.width == 21);
    CHECK(arch.elevation.height == 31);
    CHECK(arch.elevation.data.size() == 21u * 31 * 4);
    CHECK(arch.elevation.f32(0, 20, 7) == 2007.0f);
    CHECK(arch.floor_patterns.width == 20);
    CHECK(arch.floor_patterns.data.size() == 20u * 30 * 8);
}

TEST_CASE("empty lots: a lot's front row lies on the street, and it won't go where it can't")
{
    const auto shape = *empty_lot_shape(3, 3); // 3 wide, 4 deep with its street
    // A street along row 10: a lot above it has its -y row on it.
    LotSiteMap map = flat_map(30, 10);
    LotSite s = site_empty_lot(map, shape, 15.0f, 12.0f);
    CHECK(s.ok);
    CHECK(s.front_edge == 3);
    CHECK((s.x == 14 && s.y == 10 && s.size_x == 3 && s.size_y == 4));
    CHECK(s.height == 10.0f);
    // Below it, its +y row.
    s = site_empty_lot(map, shape, 15.0f, 9.0f);
    CHECK(s.ok);
    CHECK(s.front_edge == 1);
    CHECK(s.y + s.size_y - 1 == 10);
    // Far from any street.
    s = site_empty_lot(map, shape, 15.0f, 22.0f);
    CHECK(!s.ok);
    CHECK(s.problem == LotSite::Problem::NoRoad);
    // Across a second street.
    for (int x = 0; x < 30; ++x) map.roads.insert({x, 12});
    s = site_empty_lot(map, shape, 15.0f, 12.0f);
    CHECK(!s.ok);
    map = flat_map(30, 10);
    // On another lot.
    map.taken.insert({15, 12});
    s = site_empty_lot(map, shape, 15.0f, 12.0f);
    CHECK(s.problem == LotSite::Problem::Overlaps);
    map.taken.clear();
    // On a hillside.
    map.heights[static_cast<size_t>(13) * 31 + 15] = 30.0f;
    s = site_empty_lot(map, shape, 15.0f, 12.0f);
    CHECK(s.problem == LotSite::Problem::Steep);
    // Off the edge of the map.
    s = site_empty_lot(flat_map(30, 1), shape, 1.0f, 2.5f);
    CHECK(s.problem == LotSite::Problem::OffMap);
}

TEST_CASE("empty lots: a lot runs back from a street along x")
{
    const auto shape = *empty_lot_shape(3, 4); // three along the street, five deep with it
    LotSiteMap map;
    map.cells_x = map.cells_y = 30;
    map.heights.assign(31 * 31, 5.0f);
    for (int y = 0; y < 30; ++y) map.roads.insert({10, y}); // a street along column 10
    const LotSite s = site_empty_lot(map, shape, 12.5f, 15.0f);
    CHECK(s.ok);
    CHECK(s.front_edge == 0);
    CHECK((s.size_x == 5 && s.size_y == 3));
    CHECK(s.x == 10);
}
