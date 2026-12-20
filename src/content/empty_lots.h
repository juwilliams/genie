#pragma once

// Empty lots, as the Lots & Houses bin offers them: their shapes, the game's
// lot templates they are cut from, and where one can go in a neighborhood.

#include "content/lot_architecture.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace genie {

// An empty lot of the bin, in neighborhood cells (10 tiles each), in its own
// space as the game's lot templates have it: its front (the street side) is
// its -x edge, so `deep` runs back from the street along x and `wide` along
// the street, along y. A lot comes with the street in front of it: its first
// cell back is the road and sidewalks, so a "Small Lot (3x2)" is three wide
// and three deep (two for the yard, one for the street).
struct EmptyLotShape {
    int deep = 0, wide = 0;
    int template_x = 0, template_y = 0; // the template it's made from, in tiles (the same size)
};

// The shape for the bin's "Small Lot (3x2)" and the others, by the two numbers
// of its name (along the street, then back from it); nullopt for a size the
// game has no template for.
std::optional<EmptyLotShape> empty_lot_shape(int a, int b);

// The template's file name in TSData/Res/LotTemplates ("LotTemplate40x30.package").
std::string lot_template_file(const EmptyLotShape& shape, bool community);

// Cuts a lot's floors and ground heights down to `tiles_x` tiles from its front.
void cut_lot_architecture(LotArchitecture& arch, int tiles_x);

// Where an empty lot can go: the neighborhood's ground, its roads and the
// lots already on it, by cell.
struct LotSiteMap {
    int cells_x = 0, cells_y = 0;  // the neighborhood's size in cells
    std::vector<float> heights;    // (cells_x + 1) x (cells_y + 1) corner heights, y-major
    float sea_level = 0;
    std::set<std::pair<int, int>> roads; // cells with road on them
    std::set<std::pair<int, int>> taken; // cells under a lot

    float height(int x, int y) const { return heights[static_cast<size_t>(y) * (cells_x + 1) + x]; }
};

// A spot for an empty lot: its corner cell and size in the neighborhood, the
// edge that faces the street (0 -x, 1 +y, 2 +x, 3 -y, as a lot's front edge),
// the ground height it is laid at, and whether it can go there.
struct LotSite {
    int x = 0, y = 0;
    int size_x = 0, size_y = 0;
    int front_edge = 0;
    float height = 0;
    bool ok = false;
    enum class Problem { None, OffMap, NoRoad, Overlaps, Steep, Water } problem = Problem::None;
};

// How far a lot's ground may rise across it, in world units, for a lot to go there.
inline constexpr float kMaxLotSlope = 15.0f;

// The site for an empty lot centred on (`cx`, `cy`), in cells, snapped to
// whole cells and turned so its front row (its own street) lies along the
// neighborhood's street; the rest of it must be clear of streets and lots,
// and its ground gentle enough to level. `height` is the level it's laid at:
// the ground's average there.
LotSite site_empty_lot(const LotSiteMap& map, const EmptyLotShape& shape, float cx, float cy);

} // namespace genie
