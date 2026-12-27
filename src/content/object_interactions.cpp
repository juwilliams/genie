#include "content/object_interactions.h"

#include "content/hash.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <cstring>
#include <set>

namespace genie {
namespace {

uint16_t u16(std::span<const uint8_t> d, size_t at)
{
    uint16_t v = 0;
    std::memcpy(&v, d.data() + at, 2);
    return v;
}

uint32_t u32(std::span<const uint8_t> d, size_t at)
{
    uint32_t v = 0;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Bytes in an entry after its flags begin, before its motive tables, by
// format (measured over the game's own tables).
int fixed_size(uint32_t format)
{
    if (format >= 0x4C) return 42;
    if (format >= 0x4A) return 34;
    if (format >= 0x46) return 30;
    if (format == 0x45) return 26;
    if (format == 0x44) return 24;
    return -1;
}

} // namespace

std::optional<std::vector<InteractionEntry>> parse_interaction_table(std::span<const uint8_t> data, std::string& error)
{
    // A 64-byte name, a u32 (-1), the format, a u32, then the entry count.
    constexpr size_t kHeader = 64 + 12;
    if (data.size() < kHeader + 2) {
        error = "interaction table too short";
        return std::nullopt;
    }
    const uint32_t format = u32(data, 68);
    const int fixed = fixed_size(format);
    if (fixed < 0) {
        error = std::format("interaction table format 0x{:X} not supported", format);
        return std::nullopt;
    }
    const uint16_t count = u16(data, kHeader);
    size_t at = kHeader + 2;
    std::vector<InteractionEntry> out;
    for (uint16_t i = 0; i < count; ++i) {
        // action, guard, seven motive-table sizes (one per age), the fixed
        // part, then the motive tables (6 bytes a row).
        if (at + 4 + 28 + static_cast<size_t>(fixed) > data.size()) {
            error = "interaction table cut short";
            return std::nullopt;
        }
        InteractionEntry e;
        e.action = u16(data, at);
        e.guard = u16(data, at + 2);
        size_t rows = 0;
        for (int k = 0; k < 7; ++k) {
            const uint32_t n = u32(data, at + 4 + static_cast<size_t>(k) * 4);
            if (n > 256) {
                error = "interaction table motive count out of range";
                return std::nullopt;
            }
            rows += n;
        }
        const size_t f = at + 32;
        e.flags = u16(data, f);
        e.flags2 = u16(data, f + 2);
        e.name_index = u32(data, f + 4);
        out.push_back(e);
        at = f + static_cast<size_t>(fixed) + rows * 6;
    }
    if (at > data.size()) {
        error = "interaction table cut short";
        return std::nullopt;
    }
    return out;
}

bool InteractionEntry::offered_to(char age) const
{
    switch (age) {
    case 0: return true;
    case 'b': return false;
    case 'p': return (flags & kToddlers) != 0;
    case 'c': return (flags & kNoChildren) == 0;
    case 't': return (flags & kTeens) != 0;
    case 'e': return (flags & kElders) != 0;
    // (Those with neither are for scripts to push.)
    default: return (flags & kNoAdults) == 0 && (flags & (kTeens | kElders)) != 0;
    }
}

std::vector<MenuEntry> menu_entries(const std::vector<InteractionEntry>& entries, const StringTable& names, char age)
{
    std::vector<MenuEntry> out;
    for (const InteractionEntry& e : entries) {
        if (e.flags & (InteractionEntry::kNotShown | InteractionEntry::kDebug | InteractionEntry::kHidden)) continue;
        if (!e.offered_to(age)) continue;
        auto name = names.get(e.name_index);
        if (!name) continue;
        std::string n = *name;
        while (!n.empty() && std::isspace(static_cast<unsigned char>(n.back()))) n.pop_back();
        if (n.empty()) continue;
        const bool placeholder = n[0] == '*';
        if (placeholder && !e.guard) continue;
        // Entries sharing a name are alternatives (each offered when its own
        // check passes); all are kept, and the menu shows the name once.
        out.push_back({std::move(n), e.action, e.guard, e.name_index, (e.flags & InteractionEntry::kRunImmediately) != 0, placeholder});
    }
    return out;
}

std::vector<std::string> menu_names(const std::vector<InteractionEntry>& entries, const StringTable& names, char age)
{
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (MenuEntry& e : menu_entries(entries, names, age)) {
        if (!e.named_by_check && seen.insert(lower(e.name)).second) out.push_back(std::move(e.name));
    }
    return out;
}

void ObjectInteractions::index()
{
    if (m_indexed) return;
    m_indexed = true;
    // Model names: the object a model belongs to is the one listing it first
    // (others reuse it as a part); failing that, any that lists it.
    std::unordered_map<std::string, uint32_t> any;
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::TextList)) {
        if (key.instance != kModelNamesInstance) continue;
        std::string error;
        auto data = m_resources.read(key, error);
        auto list = data ? StringTable::parse(*data, error) : std::nullopt;
        if (!list) continue;
        bool first = true;
        for (size_t i = 0; i < list->count(); ++i) {
            auto name = list->get(i);
            if (!name || name->empty()) continue;
            const std::string n = lower(*name);
            if (first) m_group_of_model.emplace(n, key.group);
            any.emplace(n, key.group);
            first = false;
        }
    }
    for (auto& [n, g] : any) m_group_of_model.emplace(n, g);
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::InteractionTable)) m_tables[key.group].push_back(key);
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::SemiGlobal)) m_semi_globals.emplace(key.group, key);
}

const ObjectInteractions::Table* ObjectInteractions::table(uint32_t group)
{
    const auto keys = m_tables.find(group);
    if (keys == m_tables.end() || keys->second.empty()) return nullptr;
    const ResourceKey& first = *std::min_element(keys->second.begin(), keys->second.end(),
        [](const ResourceKey& a, const ResourceKey& b) { return a.instance < b.instance; });
    return load(static_cast<uint64_t>(group) << 32 | first.instance, first);
}

const ObjectInteractions::Table* ObjectInteractions::table(uint32_t group, uint16_t id)
{
    const auto keys = m_tables.find(group);
    if (keys == m_tables.end()) return nullptr;
    for (const ResourceKey& key : keys->second) {
        if (key.instance == id) return load(static_cast<uint64_t>(group) << 32 | id, key);
    }
    return nullptr;
}

const ObjectInteractions::Table* ObjectInteractions::load(uint64_t slot, const ResourceKey& key)
{
    if (auto it = m_loaded.find(slot); it != m_loaded.end()) return it->second ? &*it->second : nullptr;
    std::optional<Table> out;
    std::string error;
    auto data = m_resources.read(key, error);
    auto entries = data ? parse_interaction_table(*data, error) : std::nullopt;
    ResourceKey names_key = key;
    names_key.type = type_ids::InteractionStrings;
    auto names_data = entries ? m_resources.read(names_key, error) : std::nullopt;
    auto names = names_data ? StringTable::parse(*names_data, error) : std::nullopt;
    if (entries && names) out = Table{std::move(*entries), std::move(*names)};
    const auto& kept = m_loaded[slot] = std::move(out);
    return kept ? &*kept : nullptr;
}

std::optional<uint32_t> ObjectInteractions::semi_global_group(uint32_t group) const
{
    // The shared behaviour's name follows a 64-byte name, length first; its
    // group is the hash of that name.
    auto glob = m_semi_globals.find(group);
    if (glob == m_semi_globals.end()) return std::nullopt;
    std::string error;
    auto data = m_resources.read(glob->second, error);
    if (!data || data->size() <= 65 || data->size() < 65 + static_cast<size_t>((*data)[64])) return std::nullopt;
    return group_hash(std::string(reinterpret_cast<const char*>(data->data()) + 65, (*data)[64]));
}

std::vector<MenuEntry> ObjectInteractions::entries(const std::string& model, char age)
{
    index();
    auto it = m_group_of_model.find(lower(model));
    if (it == m_group_of_model.end()) return {};
    // The object's own interactions; objects with none that show use those
    // of the shared behaviour they name.
    std::vector<MenuEntry> out;
    if (const Table* t = table(it->second)) out = menu_entries(t->entries, t->names, age);
    if (out.empty()) {
        if (auto shared = semi_global_group(it->second)) {
            if (const Table* t = table(*shared)) out = menu_entries(t->entries, t->names, age);
        }
    }
    return out;
}

std::vector<MenuEntry> ObjectInteractions::entries(uint32_t group, uint32_t shared_group, uint16_t id, char age)
{
    index();
    if (id == 0 || id == 0xFFFF) return {};
    const Table* t = table(group, id);
    if (!t && shared_group) t = table(shared_group, id);
    return t ? menu_entries(t->entries, t->names, age) : std::vector<MenuEntry>{};
}

std::optional<MenuEntry> ObjectInteractions::row(uint32_t group, uint32_t shared_group, size_t row, uint16_t id)
{
    index();
    const Table* t = nullptr;
    if (id && id != 0xFFFF) {
        t = table(group, id);
        if (!t && shared_group) t = table(shared_group, id);
    }
    if (!t) t = table(group);
    if (!t && shared_group) t = table(shared_group);
    if (!t) return std::nullopt;
    // Scripts number an interaction by its name's place in the names list
    // (as The Sims did), not by its place in the table: a book's "Read" is
    // number 3, though it's the table's second entry.
    const InteractionEntry* found = nullptr;
    for (const InteractionEntry& e : t->entries) {
        if (e.name_index == row) {
            found = &e;
            break;
        }
    }
    if (!found) return std::nullopt;
    const InteractionEntry& e = *found;
    MenuEntry out;
    out.name = t->names.get(e.name_index).value_or("");
    out.action = e.action;
    out.guard = e.guard;
    out.immediate = (e.flags & InteractionEntry::kRunImmediately) != 0;
    return out;
}

std::vector<std::string> ObjectInteractions::menu(const std::string& model, char age)
{
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (MenuEntry& e : entries(model, age)) {
        if (!e.named_by_check && seen.insert(lower(e.name)).second) out.push_back(std::move(e.name));
    }
    return out;
}

} // namespace genie
