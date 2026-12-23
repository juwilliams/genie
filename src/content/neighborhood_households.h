#pragma once

#include "content/dbpf.h"
#include "content/image.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

struct Model;
struct SimRig;

// A Sim of a family moving onto a lot: from their character file (a Sim
// the neighborhood already has), or, for a Sim just made in Create a Sim
// that has no file yet, the body Create a Sim built with its rig.
struct MovingSim {
    std::filesystem::path character;
    std::shared_ptr<const Model> body;
    std::shared_ptr<const SimRig> rig;
    std::string first_name;
    uint32_t guid = 0; // the Sim's GUID in the neighborhood
    // For a new Sim, what Create a Sim chose, by the game's person data
    // numbers (a Sim with a character file has the neighborhood's own), and
    // its 64x64 RGBA head shot.
    std::vector<int16_t> person_data;
    std::shared_ptr<const std::vector<uint8_t>> portrait;
    // Its needs as it set off, for one on a trip; unset for a new arrival.
    std::optional<std::array<float, 16>> motives;
};

// A household of a neighborhood, from its family record (FAMI) and the text
// list of the same instance (its name, then its bio).
struct Household {
    uint32_t instance = 0;
    int32_t lot = 0;          // the lot it lives on; 0 when it's in the Families bin
    int64_t funds = 0;
    uint32_t flags = 0;
    std::vector<uint32_t> members; // the Sims' GUIDs
    std::string name;
    std::string bio;
    // The game keeps households for townies and other Sims who don't live in
    // the neighborhood (instances from 0x7F00), and an empty default one.
    bool playable() const { return instance != 0 && instance < 0x7F00 && !members.empty(); }
};

// A lot of a neighborhood as the neighborhood UI shows it.
struct LotSummary {
    int32_t id = 0;
    std::string name;        // the address for a house ("165 Sim Lane"), a name for a community lot
    std::string description; // a community lot's description
    uint8_t type = 0;        // 0 residential, 1 community
    uint32_t width = 0, depth = 0; // in neighborhood grid cells (a 3x3 lot is "Medium Lot (3x3)")
    bool community() const { return type == 1; }
};

// Everything the neighborhood view's panels show about one neighborhood.
struct NeighborhoodDirectory {
    std::string name, description;
    std::vector<Household> households;
    std::vector<LotSummary> lots;
    // Character files by Sim GUID (the neighborhood's Characters folder).
    std::unordered_map<uint32_t, std::filesystem::path> characters;

    const Household* household_on_lot(int32_t lot) const;
    const LotSummary* lot(int32_t id) const;
    // Households in the Families bin: playable and not on a lot.
    std::vector<const Household*> unplaced() const;

    // Whether a family from the bin may move onto a lot, as the game checks
    // it before asking "Move %s family into this lot?".
    enum class MoveIn { Ok, NoLot, Community, Occupied };
    MoveIn move_in_check(int32_t lot) const;
    // Moves the household (by instance) out of the Families bin onto `lot`.
    // False, changing nothing, when it isn't in the bin or the lot can't take it.
    bool move_in(uint32_t household, int32_t lot);
};

// Reads a neighborhood's households and lots. `language` picks the text (1 = US English).
NeighborhoodDirectory load_neighborhood_directory(const DbpfPackage& neighborhood, const std::filesystem::path& characters_folder,
    uint8_t language);

// Parses one family record (FAMI). Exposed for tests.
std::optional<Household> parse_household(std::span<const uint8_t> data);

// A Sim as the panels show it: names from its character file's text, and
// its head shot (the first portrait in the file with something drawn, on a
// see-through background).
struct SimCard {
    std::string first_name, last_name;
    std::optional<Image> portrait;
};
std::optional<SimCard> load_sim_card(const std::filesystem::path& character_file, uint8_t language);

} // namespace genie
