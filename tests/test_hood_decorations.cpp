#include "test_framework.h"

#include "content/neighborhood_catalog.h"

using namespace genie;

namespace {

// A neighborhood `n` cells a side, land at height 10 but for a lake (height
// 0, under the sea at 2) in its first column, with a street along row 5.
LotSiteMap lake_map(int n)
{
    LotSiteMap map;
    map.cells_x = map.cells_y = n;
    map.heights.assign(static_cast<size_t>(n + 1) * (n + 1), 10.0f);
    for (int y = 0; y <= n; ++y) map.heights[static_cast<size_t>(y) * (n + 1)] = 0.0f;
    map.sea_level = 2;
    for (int x = 0; x < n; ++x) map.roads.insert({x, 5});
    return map;
}

} // namespace

TEST_CASE("hood decorations: the ground's height between its corners")
{
    const LotSiteMap map = lake_map(10);
    CHECK(ground_height(map, 50, 50) == 10.0f);
    CHECK(ground_height(map, 0, 30) == 0.0f);
    CHECK(ground_height(map, 5, 30) == 5.0f); // halfway up the lake's shore
}

TEST_CASE("hood decorations: where a decoration can go")
{
    const LotSiteMap map = lake_map(10);
    using P = DecorationProblem;
    DecorationItem tree;
    tree.surface = 0;
    CHECK(decoration_spot_problem(tree, map, 25, 25, false) == P::None);
    CHECK(decoration_spot_problem(tree, map, 25, 55, false) == P::OnRoad);
    CHECK(decoration_spot_problem(tree, map, 25, 25, true) == P::OnLot);
    CHECK(decoration_spot_problem(tree, map, 1, 25, false) == P::NeedsLand);
    CHECK(decoration_spot_problem(tree, map, -1, 25, false) == P::OffMap);
    CHECK(decoration_spot_problem(tree, map, 25, 100, false) == P::OffMap);
    tree.in_lot = true; // a lot put down later clears it
    CHECK(decoration_spot_problem(tree, map, 25, 25, true) == P::None);

    DecorationItem boat;
    boat.surface = 1;
    CHECK(decoration_spot_problem(boat, map, 1, 25, false) == P::None);
    CHECK(decoration_spot_problem(boat, map, 25, 25, false) == P::NeedsWater);

    DecorationItem arch;
    arch.surface = 2;
    arch.on_road = true;
    CHECK(decoration_spot_problem(arch, map, 25, 55, false) == P::None);
    CHECK(decoration_spot_problem(arch, map, 1, 25, false) == P::None);
}
