#pragma once

#include "content/dbpf.h"
#include "content/lot_object.h"
#include "content/model.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t LotObjectManager = 0x4F626A4D; // "objM": the objects that exist on the lot
} // namespace type_ids

// The instance ids of the lot's live objects, from its object manager. A lot
// package also keeps records of objects that were deleted or moved; drawn,
// they show up as ghost copies. Nullopt if the lot has no object manager.
std::optional<std::unordered_set<uint32_t>> live_object_ids(const DbpfPackage& package);

// Doors, windows and archways cut the wall they stand in; gates sit in fences.
bool is_opening_name(std::string_view resource);
bool is_gate_name(std::string_view resource);
// Doors and gates: what swings (or slides) open as a Sim comes through.
bool swings_open(std::string_view resource);

// A door or window model measured for cutting its wall, in its own space
// turned to where it is thinnest (straight, or 45 degrees for diagonal
// ones). The outline is what the object covers face-on, column by column.
struct OpeningShape {
    float min[3] = {}, max[3] = {};
    float angle = 0;
    std::vector<float> tops, bottoms; // per column; NaN where it covers nothing
};

std::optional<OpeningShape> measure_opening(const Model& model, bool is_door);

// A hole in a wall, in lot space: the stretch of wall line it covers (a to
// b) and its bottom and top. `edge_a`/`edge_b` say whether its ends are the
// opening's real ends (rather than a neighbouring piece of the same one).
struct WallOpening {
    float a[2] = {}, b[2] = {};
    float z0 = 0, z1 = 0;
    bool edge_a = true, edge_b = true;
    size_t owner = 0; // index of the object that made it
};

// The wall holes for one placed door or window.
void add_openings(const LotObject& object, size_t owner, const OpeningShape& shape, std::vector<WallOpening>& out);

// One opening's pieces joined into a single span (lowest bottom, highest top).
WallOpening opening_extent(const std::vector<const WallOpening*>& pieces);

// Whether two spans lie on one wall line and mostly cover each other: one
// door or window replaced the other.
bool openings_overlap(const WallOpening& a, const WallOpening& b);

// The object's facing: rotation about the vertical axis, in radians.
float object_yaw(const LotObject& object);

} // namespace genie
