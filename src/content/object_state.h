#pragma once

#include "content/dbpf.h"
#include "content/resource_index.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t ObjectState = 0x584F424A;          // XOBJ: a lot object's saved state, by object id
inline constexpr uint32_t ObjectSaveTypes = 0x6F626A74;      // OBJT: save type -> object GUID
inline constexpr uint32_t SimDescription = 0xAACE2EFB;       // SDSC: a Sim's description in the neighbourhood
inline constexpr uint32_t SimRelationship = 0xCC364C2A;      // SREL: how one Sim feels about another
inline constexpr uint32_t PersonState = 0x50455253;          // PERS: a Sim's running state on a lot, by object id
inline constexpr uint32_t Family = 0x46414D49;               // FAMI: a family: its lot, money and members
} // namespace type_ids

// What the game saved about one object on a lot: where it is and the
// numbers its scripts keep.
struct ObjectState {
    uint16_t id = 0;
    uint32_t guid = 0; // its object definition
    float x = 0, y = 0;
    int level = 0;
    std::vector<int16_t> attributes;
    std::vector<int16_t> semi_attributes;
    std::vector<int16_t> data; // the object data fields (graphic, direction, ...)
};

// The saved state of a lot's objects, by object id. Empty when the lot's
// save format isn't one this reads; `error` says why.
std::unordered_map<uint16_t, ObjectState> load_object_states(const DbpfPackage& lot, std::string& error);

// The GUID of each object the lot's object manager lists, by object id
// (objects saved without a state of their own, such as chimney pieces, too).
std::unordered_map<uint16_t, uint32_t> object_guids(const DbpfPackage& lot);

// A placed part of a multi-tile object: which kind (its definitions' group and
// master id), which part of it, where that part is in the whole (its
// definition's section: x in the high byte, y in the low), and where it stands
// on the lot, if the lot says.
struct PlacedPart {
    int16_t id = 0;
    uint64_t kind = 0;
    uint32_t guid = 0;
    uint16_t section = 0;
    bool placed = false;
    float x = 0, y = 0;
};
// The parts put together into whole objects: each part's id with the lowest of
// its whole's. Parts belong together when they stand as far apart as their
// sections do and no two are the same part; of those that could, the ones
// with the closest ids.
std::unordered_map<int16_t, int16_t> whole_objects(const std::vector<PlacedPart>& parts);

// Sims' person data (age, gender, skills, personality, job, ...) from the
// neighbourhood's Sim descriptions, by the Sim's GUID.
std::unordered_map<uint32_t, std::vector<int16_t>> load_person_data(const DbpfPackage& neighborhood);

// Each Sim's neighbor id (the instance of its Sim description), by GUID.
std::unordered_map<uint32_t, uint16_t> load_neighbor_ids(const DbpfPackage& neighborhood);

// How one Sim feels about another (a SREL record), -100 to 100.
struct Relationship {
    int daily = 0, lifetime = 0;
    // The game's state bits: 0x1 crush, 0x2 love, 0x4 engaged, 0x8 married,
    // 0x10 friends, 0x20 best friends, 0x80 enemies, 0x8000 known.
    uint32_t flags = 0;
    // How they're related, if at all: 0 not family, 1 parent, 2 child,
    // 3 sibling, 4 grandparent, 5 grandchild, 6 aunt or uncle, 7 niece or
    // nephew, 8 cousin, 9 spouse.
    int family = 0;
};
// Every Sim's relationships with others, by neighbor ids: from -> [(to, relationship)].
std::unordered_map<uint16_t, std::vector<std::pair<uint16_t, Relationship>>> load_relationships(const DbpfPackage& neighborhood);

// The lot keeps a newer copy of a Sim's person data with its running state.
// Finds it (by the personality, which doesn't change while playing) and
// copies it over `data`; false when the lot has none for `id`. `motives`,
// when given, gets the Sim's motives as saved just before it, by the game's
// motive numbering (3 mood, 5 energy, 6 comfort, 7 hunger, 8 hygiene,
// 9 bladder, 13 environment, 14 social, 15 fun), -100 to 100.
bool update_person_data_from_lot(const DbpfPackage& lot, uint16_t id, std::vector<int16_t>& data,
    std::array<float, 16>* motives = nullptr);

// The money of the family living on the lot with this instance number, from
// the neighbourhood's family records; nothing when no family lives there.
std::optional<int64_t> family_funds(const DbpfPackage& neighborhood, uint32_t lot_instance);
// The instance of the family record of the household living on a lot.
std::optional<uint32_t> family_on_lot(const DbpfPackage& neighborhood, uint32_t lot_instance);
// The GUIDs of the Sims of the household living on a lot (its family
// record's members); empty when no family lives there.
std::vector<uint32_t> family_members(const DbpfPackage& neighborhood, uint32_t lot_instance);

// The game's object definitions, found by GUID.
struct ObjectDefinition {
    std::string name;
    uint32_t group = 0; // where the object's scripts, tables and strings live
    uint32_t instance = 0; // its own id in that group
    std::array<uint16_t, 108> fields{};
};

// The models an object draws (its "Model - Names" text list), lowercase;
// empty when it has none.
std::vector<std::string> object_model_names(const ResourceIndex& resources, const ObjectDefinition& def);

// What goes in each of an object's container slots, by the slot's number: the
// kind of place it is (1 the floor, 2 a coffee table's top, 3 a desk's or
// dining table's, 4 a counter's, 5 only what scripts put there, 6 a sofa,
// 8 an end table's, 9 a sink's place in a counter, 10 the space under a
// counter's top, 11 a mantelpiece...). An object says in its "allowed
// heights" (object data 4) where it can go: bit n - 1 for places of kind n.
std::vector<int> container_slot_kinds(const ResourceIndex& resources, const ObjectDefinition& def);

// Where an object holds what sits in its container slot `slot` (the slot
// number an object in it saves): the name of the bone in the object's model
// ("slot_counter_std_0"), lowercase, or empty for the model's own origin.
// Read from the object's SLOT resource, whose container slots each name a
// bone from its "Model - Bones" text list. nullopt when it has no such slot.
std::optional<std::string> container_slot_bone(const ResourceIndex& resources, const ObjectDefinition& def, int slot);

class ObjectDefinitions {
public:
    explicit ObjectDefinitions(const ResourceIndex& resources) : m_resources(resources) {}
    const ObjectDefinition* find(uint32_t guid);
    // The GUIDs of the definitions in an object group (a multi-tile object's parts share one).
    std::vector<uint32_t> in_group(uint32_t group);

private:
    void index();
    const ResourceIndex& m_resources;
    bool m_indexed = false;
    std::unordered_map<uint32_t, std::vector<uint32_t>> m_by_group;
    std::unordered_map<uint32_t, ResourceKey> m_keys;
    std::unordered_map<uint32_t, std::optional<ObjectDefinition>> m_loaded;
};

} // namespace genie
