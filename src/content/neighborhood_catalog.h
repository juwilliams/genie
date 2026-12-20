#pragma once

// The neighborhood's decorations catalog (the puck's Decorations panel):
// the trees, stones, landmarks, effects and odds and ends the game lets a
// player put down over the neighborhood. Each is a property set in
// Catalog/CANHObjects (the same ones the neighborhood's own decorations are
// read with, see load_neighborhood_objects), its name in a text list beside it.

#include "content/empty_lots.h"
#include "content/resource_index.h"

#include <cstdint>
#include <string>
#include <vector>

namespace genie {

struct DecorationItem {
    uint32_t guid = 0;
    std::string name, description;
    std::string model;       // its model, without "_cres"
    std::string sort;        // the panel's group: flora, stone, landmark, effects or misc
    bool on_road = false;    // may stand on a road
    bool in_lot = false;     // may stand on a lot
    bool lot_clears = false; // goes when a lot is put down over it
    int surface = 0;         // 0: on land, 1: on water, 2: either
    uint32_t thumbnail = 0;  // the game's picture of it in ui.package (0: none, drawn from its model)
};

// The decorations the catalog shows, in the game's order (by guid); with
// `all`, the ones it hides too (cars, the parking lot), which a
// neighborhood may have.
std::vector<DecorationItem> load_decoration_catalog(const ResourceIndex& index, uint8_t language, bool all = false);

// Where a decoration can't go, for a spot (x, y) in the neighborhood's own
// units (10 a cell); `on_lot`: the spot is on a lot.
enum class DecorationProblem { None, OffMap, OnRoad, OnLot, NeedsLand, NeedsWater };
DecorationProblem decoration_spot_problem(const DecorationItem& item, const LotSiteMap& map, float x, float y, bool on_lot);

// The ground's height at (x, y), from the map's corner heights.
float ground_height(const LotSiteMap& map, float x, float y);

// The tools the panel offers over the neighborhood.
enum class DecorationTool {
    None,
    Place,      // a decoration from the catalog follows the mouse
    Hand,       // picks one up to move it (Delete takes it away)
    Eyedropper, // picks a kind of decoration off the neighborhood
};

} // namespace genie
