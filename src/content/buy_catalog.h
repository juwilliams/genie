#pragma once

#include "content/resource_index.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace genie {

// What Buy mode sells: every object definition (OBJD) with a price and a
// place in the catalog, as the game lists them. An object's catalog name and
// description are in its group's catalog strings (CTSS), its model in the
// group's model names (STR# 0x85).
struct BuyItem {
    // An object, or (Build mode) a floor or wall covering, a fence (`guid`
    // its style, `model` its rail), or one of Build mode's tools (`tool`:
    // "wall", "room", and the terrain tools "raise", "lower", "flatten").
    // A roof pattern is Kind::Roof (`guid` its style, `material` its top texture);
    // the roof types are tools ("roof:<RoofEntry::Type>").
    enum class Kind { Object, Floor, Wall, Tool, Fence, Roof, TerrainPaint } kind = Kind::Object;
    std::string tool;
    bool build = false; // sold in Build mode
    uint32_t guid = 0;
    uint32_t group = 0;
    std::string name;
    std::string description;
    std::string model; // the CRES name without "_cres"
    int price = 0;
    uint16_t room_sort = 0;        // BuyRoom bits
    uint16_t function_sort = 0;    // BuyFunction bits
    uint16_t function_subsort = 0; // bits within the function, the game's sub-categories
    uint16_t community_sort = 0;
    // How much it fills each need, as the catalog shows it: hunger, comfort,
    // hygiene, bladder, energy, fun, environment.
    std::array<int16_t, 7> ratings{};
    uint16_t skills = 0; // BuySkill bits: cooking, mechanical, logic, body, creativity, charisma, study, cleaning
    // Build mode's objects: a type (BuildType) and the bits of its sub-categories.
    uint16_t build_type = 0, build_subsort = 0;
    // Floors and walls: the covering's material, and its sub-category ("wood", "paint", ...).
    std::string material;
    std::string subsort;
};

// OBJD word fields (from the end of the 64-byte name) that the catalog reads.
namespace objd_field {
inline constexpr size_t MasterId = 0x0A;   // which multi-tile object it belongs to (0: none)
inline constexpr size_t PartNumber = 0x0B; // which tile of it, or 0xFFFF for the whole
inline constexpr size_t LeadTile = 0x3F; // 1 on the tile that has the model and stands for the whole
inline constexpr size_t Guid = 0x0E;          // and 0x0F
inline constexpr size_t Price = 0x12;
inline constexpr size_t InitialDepreciation = 0x23; // what selling a used object takes off its price
inline constexpr size_t DepreciationLimit = 0x26;   // the least it can be worth
inline constexpr size_t RoomSort = 0x27;
inline constexpr size_t FunctionSort = 0x28;
inline constexpr size_t CatalogStrings = 0x29; // CTSS instance
inline constexpr size_t BuildType = 0x45;
inline constexpr size_t BuildSubsort = 0x4A;
inline constexpr size_t RatingHunger = 0x52;   // then comfort, hygiene, bladder, energy, fun, environment
inline constexpr size_t Skills = 0x59;
inline constexpr size_t FunctionSubsort = 0x5E;
inline constexpr size_t CommunitySort = 0x64;
} // namespace objd_field

namespace buy_function {
inline constexpr uint16_t Seating = 0x001, Surfaces = 0x002, Appliances = 0x004, Electronics = 0x008, Plumbing = 0x010,
                          Decorative = 0x020, General = 0x040, Lighting = 0x080, Hobbies = 0x100;
} // namespace buy_function

namespace buy_room {
inline constexpr uint16_t Kitchen = 0x001, Bedroom = 0x002, Bathroom = 0x004, Living = 0x008, Outside = 0x010,
                          Dining = 0x020, Misc = 0x040, Study = 0x080, Kids = 0x100;
} // namespace buy_room

namespace build_type {
// Columns (subsort 0x08), staircases (0x20), pool parts (0x40).
inline constexpr uint16_t General = 1;
// Trees (0x01), shrubs (0x02), flowers (0x04).
inline constexpr uint16_t Garden = 4;
// Doors (0x01), multi-story windows (0x02), windows (0x04), gates (0x08), arches (0x10).
inline constexpr uint16_t Openings = 8;
} // namespace build_type

// Sorted as the catalog shows them: cheapest first, then by name. Buy
// mode's objects, then Build mode's: its objects (doors, windows, stairs,
// plants, columns, fireplaces, gates) and its floor and wall coverings.
std::vector<BuyItem> load_buy_catalog(const ResourceIndex& resources, uint8_t language);

// The models (lowercase CRES names without "_cres") of Build mode's arches:
// openings sorted under arches (BuildType Openings, subsort 0x10). They are
// named "door..." like doors but have no door to swing, open or shut.
std::unordered_set<std::string> load_archway_models(const ResourceIndex& resources);

// What selling an object that has been on the lot gives back: its price less
// its first depreciation (OBJD), never below its depreciation limit (the
// least it can be worth).
int buy_sale_value(int price, uint16_t initial_depreciation, uint16_t depreciation_limit);

// Where to stand an object so it covers whole tiles nearest a point on the
// lot: `outline` is what it covers on the plan in its own space (min x, min y,
// max x, max y), turned by `quarter` quarter turns. Its origin always stands
// in the middle of a tile, as the game saves them (a two-tile object's in its
// first tile).
std::array<float, 2> snap_to_tiles(const std::array<float, 4>& outline, int quarter, float x, float y);

} // namespace genie
