#pragma once

#include "content/dbpf.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t FamilyTies = 0x8C870743; // FAMT: who is whose parent, child, brother or sister, spouse
} // namespace type_ids

// One Sim's family as the neighbourhood's family ties record keeps it, by
// neighbor ids (the Sims' description instances).
struct FamilyTies {
    std::vector<uint16_t> parents, children, siblings, spouses;
};

// The family ties record: a version, a count, then for each Sim its id, a
// flag, a count and that many ties (a kind and the other Sim's id). The
// kinds: 0 and 1 a parent, 2 a spouse, 3 a brother or sister, 4 a child.
std::unordered_map<uint16_t, FamilyTies> parse_family_ties(std::span<const uint8_t> data);
std::unordered_map<uint16_t, FamilyTies> load_family_ties(const DbpfPackage& neighborhood);

// Everyone in a neighbourhood's family trees: their ties, their character
// file (for the portrait and name) and whether they've died.
struct FamilyGraph {
    struct Sim {
        FamilyTies ties;
        std::filesystem::path character; // empty when the Sim has no character file
        bool dead = false;
    };
    std::unordered_map<uint16_t, Sim> sims;

    // The Sim with this character file, if they're in the graph.
    std::optional<uint16_t> find(const std::filesystem::path& character) const;
    const Sim* sim(uint16_t id) const;
};

// Builds the graph from the neighbourhood: its ties, each Sim's guid (by
// neighbor id), person data (by guid; data 68 is set once a Sim has died)
// and character file (by guid).
FamilyGraph build_family_graph(std::unordered_map<uint16_t, FamilyTies> ties, const std::unordered_map<uint32_t, uint16_t>& neighbor_ids,
    const std::unordered_map<uint32_t, std::vector<int16_t>>& person_data,
    const std::unordered_map<uint32_t, std::filesystem::path>& characters);

// The family tree the Relationships panel's Family Tree button shows, as
// the game lays it out around one Sim: two rows of ancestors above them
// (parents, then grandparents), their brothers and sisters to their left
// and spouse to their right, and two rows of descendants below.
struct FamilyTreeLayout {
    struct Node {
        uint16_t id = 0;
        int row = 0;     // -2 grandparents .. 0 the Sim's own row .. 2 grandchildren
        float x = 0;     // the centre, in slots (one portrait and its gap) from the Sim's
        bool focus = false;
        bool more = false; // has family the tree doesn't show (the game's "...")
    };
    std::vector<Node> nodes;
    // Parents (one or two nodes) and their children shown in the row below.
    struct Brood {
        std::vector<size_t> parents, children; // into nodes, left to right
    };
    std::vector<Brood> broods;
    // Spouses side by side with no children shown: joined under their feet.
    std::vector<std::pair<size_t, size_t>> couples;
    int top_row = 0, bottom_row = 0;
    float left = 0, right = 0; // the outermost centres, in slots
};
FamilyTreeLayout lay_out_family_tree(const FamilyGraph& graph, uint16_t focus, int ancestor_levels = 2, int descendant_levels = 2);

} // namespace genie
