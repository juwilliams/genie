#pragma once

#include "content/resource_index.h"
#include "content/string_table.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t InteractionTable = 0x54544142;   // TTAB: an object's interactions
inline constexpr uint32_t InteractionStrings = 0x54544173; // TTAs: their names (STR# layout)
inline constexpr uint32_t SemiGlobal = 0x474C4F42;         // GLOB: names the shared behaviour an object uses
} // namespace type_ids

// An object's model-name list: STR# instance 0x85 in the object's group.
inline constexpr uint32_t kModelNamesInstance = 0x85;

// One row of an interaction table. `flags` says who may use it and how it
// shows; `name_index` points into the matching TTAs.
struct InteractionEntry {
    uint16_t action = 0, guard = 0; // behaviour trees run to do it / to check it is offered
    uint16_t flags = 0;
    uint16_t flags2 = 0;
    uint32_t name_index = 0;

    // Bits of `flags`.
    static constexpr uint16_t kRunImmediately = 0x0004;
    static constexpr uint16_t kNotShown = 0x0020; // offered by other objects' scripts (being shooed away, ...)
    static constexpr uint16_t kDebug = 0x0080;
    static constexpr uint16_t kGrownUps = 0x0C00; // teens, adults and elders
    static constexpr uint16_t kHidden = 0x8000;   // sub-steps of other interactions
};

// Parses a TTAB. Formats 0x44 and newer are read; older ones give nullopt.
std::optional<std::vector<InteractionEntry>> parse_interaction_table(std::span<const uint8_t> data, std::string& error);

// The names a Sim's pie menu shows for these interactions: without debug,
// cheat ("*...") or hidden ones, once each, in table order. `grown_up` is a
// teen, adult or elder; those only get interactions meant for them.
std::vector<std::string> menu_names(const std::vector<InteractionEntry>& entries, const StringTable& names, bool grown_up);

// A pie menu entry with the scripts behind it.
struct MenuEntry {
    std::string name;
    uint16_t action = 0, guard = 0; // guard 0: always offered
    uint32_t name_index = 0;        // its number, as scripts know it ("ci: Current Interaction Index")
};
std::vector<MenuEntry> menu_entries(const std::vector<InteractionEntry>& entries, const StringTable& names, bool grown_up);

// Finds a placed object's interactions from its model name, through the
// game's object definitions.
class ObjectInteractions {
public:
    explicit ObjectInteractions(const ResourceIndex& resources) : m_resources(resources) {}

    // Pie menu names for the object drawn with `model` (a CRES name without
    // "_cres"); empty when it has none or isn't known.
    std::vector<std::string> menu(const std::string& model, bool grown_up);
    std::vector<MenuEntry> entries(const std::string& model, bool grown_up);
    // The interactions of the object's own kind: table `id` (its definition's
    // field 7), in its own group or else in the behaviour it shares. Several
    // kinds share a model, or a group: by model alone the teddy bear had the
    // menu of a walking test that borrows its looks.
    static constexpr size_t kTableField = 7;
    std::vector<MenuEntry> entries(uint32_t group, uint32_t shared_group, uint16_t id, bool grown_up);

    size_t known_models() { index(); return m_group_of_model.size(); }
    // Interaction number `row` of an object group's own interaction table
    // (or, when it has none, of the shared behaviour's), with its name;
    // nullopt if none. Scripts (Push Interaction) number an entry by its
    // name's place in the names list, not by its place in the table.
    // `id` is the table the object names; without it, the group's first.
    std::optional<MenuEntry> row(uint32_t group, uint32_t shared_group, size_t row, uint16_t id = 0);

private:
    void index();
    struct Table {
        std::vector<InteractionEntry> entries;
        StringTable names;
    };
    const Table* table(uint32_t group);              // its first table
    const Table* table(uint32_t group, uint16_t id); // the one numbered so
    const Table* load(uint64_t slot, const ResourceKey& key);
    std::optional<uint32_t> semi_global_group(uint32_t group) const;

    const ResourceIndex& m_resources;
    bool m_indexed = false;
    std::unordered_map<std::string, uint32_t> m_group_of_model; // lower-case model name -> object group
    std::unordered_map<uint32_t, std::vector<ResourceKey>> m_tables;   // group -> TTAB keys
    std::unordered_map<uint32_t, ResourceKey> m_semi_globals;          // object group -> its GLOB
    std::unordered_map<uint64_t, std::optional<Table>> m_loaded;       // group and table id -> parsed table
};

} // namespace genie
