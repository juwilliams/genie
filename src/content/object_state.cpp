#include "content/object_state.h"
#include "content/neighborhood_households.h"
#include "content/sim.h"
#include "content/string_table.h"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <format>

namespace genie {
namespace {

// Reads little-endian values, failing (rather than reading past the end)
// once the data runs out.
struct Reader {
    std::span<const uint8_t> d;
    size_t at = 0;
    bool ok = true;

    template <typename T>
    T get()
    {
        T v{};
        if (at + sizeof(T) > d.size()) {
            ok = false;
            return v;
        }
        std::memcpy(&v, d.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    std::vector<int16_t> shorts(size_t n)
    {
        std::vector<int16_t> out;
        if (n > 4096) {
            ok = false;
            return out;
        }
        for (size_t i = 0; i < n && ok; ++i) out.push_back(get<int16_t>());
        return out;
    }
};

const DbpfEntry* entry_of(const DbpfPackage& p, uint32_t type, uint32_t instance)
{
    for (const auto& e : p.entries()) {
        if (e.key.type == type && e.key.instance == instance) return &e;
    }
    return nullptr;
}

} // namespace

namespace {
// The object module (objM): the save format version and each object's save
// type; and the save type table (OBJT): each type's GUID. False (with
// `error`) when the lot has neither or they aren't a format this reads.
bool read_save_types(const DbpfPackage& lot, uint32_t& version, std::unordered_map<uint16_t, int32_t>& save_type,
    std::unordered_map<int32_t, uint32_t>& guid_of, std::string& error)
{
    const DbpfEntry* module = entry_of(lot, 0x4F626A4D, 1);
    const DbpfEntry* types = entry_of(lot, type_ids::ObjectSaveTypes, 0);
    if (!module || !types) {
        error = "no object module or save type table";
        return false;
    }
    auto m = lot.read(*module, error);
    auto t = lot.read(*types, error);
    if (!m || !t) return false;
    Reader mr{*m, 64};
    mr.get<uint32_t>();
    version = mr.get<uint32_t>();
    if (mr.get<uint32_t>() != 0x4F626A4D) {
        error = "object module header not recognised";
        return false;
    }
    const uint32_t count = mr.get<uint32_t>();
    for (uint32_t i = 0; i < count && mr.ok; ++i) {
        const int32_t id = mr.get<int32_t>();
        const int32_t type = mr.get<int32_t>();
        if (mr.ok) save_type[static_cast<uint16_t>(id)] = type;
    }
    // Save types, in order: GUID and a few numbers, until a zero GUID.
    Reader tr{*t, 64};
    if (tr.get<uint32_t>() != type_ids::ObjectSaveTypes || tr.get<uint32_t>() < 0x49) {
        error = "save type table not recognised";
        return false;
    }
    tr.get<uint32_t>();
    while (tr.ok) {
        const uint32_t guid = tr.get<uint32_t>();
        if (guid == 0 || !tr.ok) break;
        for (int k = 0; k < 5; ++k) tr.get<int32_t>();
        const int16_t type = tr.get<int16_t>();
        tr.get<int16_t>();
        const uint8_t name_length = tr.get<uint8_t>();
        tr.at += name_length;
        tr.get<uint32_t>();
        tr.get<int32_t>();
        guid_of.emplace(type, guid);
    }
    return true;
}
} // namespace

std::unordered_map<uint16_t, uint32_t> object_guids(const DbpfPackage& lot)
{
    std::unordered_map<uint16_t, uint32_t> out;
    uint32_t version = 0;
    std::unordered_map<uint16_t, int32_t> save_type;
    std::unordered_map<int32_t, uint32_t> guid_of;
    std::string error;
    if (!read_save_types(lot, version, save_type, guid_of, error)) return out;
    for (const auto& [id, type] : save_type) {
        if (auto g = guid_of.find(type); g != guid_of.end()) out.emplace(id, g->second);
    }
    return out;
}

std::vector<std::string> object_model_names(const ResourceIndex& resources, const ObjectDefinition& def)
{
    constexpr uint32_t kModelNames = 0x85; // the "Model - Names" STR#
    std::vector<std::string> out;
    std::string error;
    const auto data = resources.read({type_ids::TextList, def.group, kModelNames, 0}, error);
    const auto names = data ? StringTable::parse(*data, error) : std::nullopt;
    if (!names) return out;
    for (size_t i = 0; i < names->count(); ++i) {
        auto name = names->get(i);
        if (!name || name->empty()) continue;
        for (char& c : *name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        out.push_back(std::move(*name));
    }
    return out;
}

std::unordered_map<uint16_t, ObjectState> load_object_states(const DbpfPackage& lot, std::string& error)
{
    std::unordered_map<uint16_t, ObjectState> out;
    uint32_t version = 0;
    std::unordered_map<uint16_t, int32_t> save_type;
    std::unordered_map<int32_t, uint32_t> guid_of;
    if (!read_save_types(lot, version, save_type, guid_of, error)) return out;
    // Object data fields saved per format version.
    size_t data_count = 0;
    // (0xAC, the community lots the game shipped, lays them out as 0xAD
    // does, up to and past the data.)
    if (version == 0xAD || version == 0xAC) data_count = 0x58;
    else if (version == 0xD8) data_count = 0x72;
    else {
        error = std::format("object save version 0x{:X} not supported", version);
        return out;
    }
    for (const auto& e : lot.entries()) {
        if (e.key.type != type_ids::ObjectState) continue;
        auto d = lot.read(e, error);
        if (!d) continue;
        Reader r{*d, 64 + 16};
        ObjectState s;
        s.id = static_cast<uint16_t>(e.key.instance);
        s.y = r.get<float>();
        s.x = r.get<float>();
        s.level = r.get<int32_t>();
        r.get<uint16_t>();
        r.get<float>();
        r.get<int32_t>();
        r.get<int16_t>();
        if (version > 0xD6) r.get<float>();
        s.attributes = r.shorts(static_cast<size_t>(std::max<int16_t>(0, r.get<int16_t>())));
        s.semi_attributes = r.shorts(static_cast<size_t>(std::max<int16_t>(0, r.get<int16_t>())));
        r.shorts(8); // the thread's temps
        s.data = r.shorts(data_count);
        if (!r.ok) continue;
        if (auto st = save_type.find(s.id); st != save_type.end()) {
            if (auto g = guid_of.find(st->second); g != guid_of.end()) s.guid = g->second;
        }
        out.emplace(s.id, std::move(s));
    }
    return out;
}

std::vector<int> container_slot_kinds(const ResourceIndex& resources, const ObjectDefinition& def)
{
    constexpr uint32_t kSlotType = 0x534C4F54; // SLOT
    constexpr size_t kSlotIdField = 20;        // OBJD field: the SLOT's instance
    std::vector<int> kinds;
    std::string error;
    // (Laid out as container_slot_bone reads it.)
    const auto data = resources.read({kSlotType, def.group, def.fields[kSlotIdField], 0}, error);
    if (!data || data->size() < 80) return kinds;
    Reader r{*data, 68};
    const uint32_t version = r.get<uint32_t>();
    r.get<uint32_t>();
    const uint32_t count = r.get<uint32_t>();
    if (version < 0x40 || count == 0 || count > 256) return kinds;
    const size_t size = (data->size() - 80) / count;
    if (size < 78) return kinds;
    for (uint32_t i = 0; i < count; ++i) {
        Reader item{*data, 80 + i * size};
        if (item.get<uint16_t>() != 0) continue;
        item.at = 80 + i * size + 58;
        kinds.push_back(item.get<int32_t>());
    }
    return kinds;
}

std::optional<std::string> container_slot_bone(const ResourceIndex& resources, const ObjectDefinition& def, int slot)
{
    constexpr uint32_t kSlotType = 0x534C4F54; // SLOT
    constexpr uint32_t kBoneNames = 0x90;      // the "Model - Bones" STR#
    constexpr size_t kSlotIdField = 20;        // OBJD field: the SLOT's instance
    if (slot < 0) return std::nullopt;
    std::string error;
    const auto data = resources.read({kSlotType, def.group, def.fields[kSlotIdField], 0}, error);
    // 64-byte name, then 0, version, "TOLS" and the slot count; then the
    // slots, all one size. The Sims 2's slots (version 0x40 and up) end with
    // the index of their bone in the bone names.
    if (!data || data->size() < 80) return std::nullopt;
    Reader r{*data, 64};
    r.get<uint32_t>();
    const uint32_t version = r.get<uint32_t>();
    r.get<uint32_t>();
    const uint32_t count = r.get<uint32_t>();
    if (version < 0x40 || count == 0 || count > 256) return std::nullopt;
    const size_t size = (data->size() - 80) / count;
    if (size < 78) return std::nullopt;
    // Slot numbers count the container slots (type 0) only.
    int seen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        Reader item{*data, 80 + i * size};
        if (item.get<uint16_t>() != 0) continue;
        if (seen++ != slot) continue;
        item.at = 80 + i * size + 70;
        const int32_t bone = item.get<int32_t>();
        if (!item.ok || bone < 0) return std::nullopt;
        const auto names_data = resources.read({type_ids::TextList, def.group, kBoneNames, 0}, error);
        const auto names = names_data ? StringTable::parse(*names_data, error) : std::nullopt;
        const auto name = names ? names->get(static_cast<size_t>(bone)) : std::nullopt;
        if (!name) return std::nullopt;
        // An entry can list several bones ("a,b,c"); the first is the slot.
        std::string out = name->substr(0, name->find(','));
        for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }
    return std::nullopt;
}

void ObjectDefinitions::index()
{
    if (m_indexed) return;
    m_indexed = true;
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::ObjectDefinition)) {
        std::string error;
        auto d = m_resources.read(key, error);
        if (!d || d->size() < 96) continue;
        uint32_t g = 0;
        std::memcpy(&g, d->data() + 92, 4); // fields 14-15
        if (m_keys.emplace(g, key).second) m_by_group[key.group].push_back(g);
    }
}

std::vector<uint32_t> ObjectDefinitions::in_group(uint32_t group)
{
    index();
    auto it = m_by_group.find(group);
    return it == m_by_group.end() ? std::vector<uint32_t>{} : it->second;
}

const ObjectDefinition* ObjectDefinitions::find(uint32_t guid)
{
    index();
    if (auto it = m_loaded.find(guid); it != m_loaded.end()) return it->second ? &*it->second : nullptr;
    std::optional<ObjectDefinition> def;
    if (auto k = m_keys.find(guid); k != m_keys.end()) {
        std::string error;
        if (auto d = m_resources.read(k->second, error); d && d->size() >= 64 + 2) {
            ObjectDefinition o;
            o.name = std::string(reinterpret_cast<const char*>(d->data()), strnlen(reinterpret_cast<const char*>(d->data()), 64));
            o.group = k->second.group;
            o.instance = k->second.instance;
            for (size_t i = 0; i < o.fields.size() && 64 + i * 2 + 2 <= d->size(); ++i) {
                std::memcpy(&o.fields[i], d->data() + 64 + i * 2, 2);
            }
            def = std::move(o);
        }
    }
    auto& slot = m_loaded[guid];
    slot = std::move(def);
    return slot ? &*slot : nullptr;
}

// A Sim description: three header words, then the person data (170 values
// in the base game's version 0x20), then the Sim's instance and GUID.
namespace {

// Calls `fn(instance, guid, person data)` for each Sim description (SDSC) of
// the neighbourhood whose layout this knows.
template <typename Fn>
void for_each_sim_description(const DbpfPackage& neighborhood, Fn&& fn)
{
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::SimDescription) continue;
        std::string error;
        const auto data = neighborhood.read(e, error);
        if (!data || data->size() < 0x0C + 6) continue;
        // Where the instance and GUID follow the person data: fixed for the
        // version known, else the first place the Sim's own instance shows up.
        uint32_t version = 0;
        std::memcpy(&version, data->data() + 4, 4);
        size_t tail = 0;
        auto instance_at = [&](size_t at) {
            uint16_t v = 0;
            std::memcpy(&v, data->data() + at, 2);
            return at + 6 <= data->size() && v == static_cast<uint16_t>(e.key.instance);
        };
        if (version == 0x20 && instance_at(0x0C + 170 * 2)) {
            tail = 0x0C + 170 * 2;
        } else {
            for (size_t at = 0x0C + 160 * 2; at + 6 <= data->size() && !tail; at += 2) {
                if (instance_at(at)) tail = at;
            }
        }
        if (!tail) continue;
        uint32_t guid = 0;
        std::memcpy(&guid, data->data() + tail + 2, 4);
        if (!guid) continue;
        std::vector<int16_t> values((tail - 0x0C) / 2);
        std::memcpy(values.data(), data->data() + 0x0C, values.size() * 2);
        fn(static_cast<uint16_t>(e.key.instance), guid, std::move(values));
    }
}

} // namespace

std::unordered_map<int16_t, int16_t> whole_objects(const std::vector<PlacedPart>& parts)
{
    struct Pair {
        bool unplaced;
        int apart; // in ids
        size_t a, b;
        auto operator<=>(const Pair&) const = default;
    };
    const auto fits = [&](size_t a, size_t b) {
        constexpr float kSlack = 0.3f;
        const PlacedPart &p = parts[a], &q = parts[b];
        if (p.guid == q.guid) return false;
        if (!p.placed || !q.placed) return true;
        const float across = static_cast<float>((p.section >> 8) - (q.section >> 8)), along = static_cast<float>((p.section & 0xFF) - (q.section & 0xFF));
        return std::fabs(std::hypot(p.x - q.x, p.y - q.y) - std::hypot(across, along)) < kSlack;
    };
    std::unordered_map<uint64_t, std::vector<size_t>> kinds;
    for (size_t i = 0; i < parts.size(); ++i) kinds[parts[i].kind].push_back(i);
    std::vector<Pair> pairs;
    for (const auto& [kind, of] : kinds) {
        for (size_t i = 0; i < of.size(); ++i) {
            for (size_t j = i + 1; j < of.size(); ++j) {
                if (!fits(of[i], of[j])) continue;
                pairs.push_back({!parts[of[i]].placed || !parts[of[j]].placed, std::abs(parts[of[i]].id - parts[of[j]].id), of[i], of[j]});
            }
        }
    }
    std::ranges::sort(pairs);
    std::vector<std::vector<size_t>> wholes(parts.size());
    std::vector<size_t> in(parts.size());
    for (size_t i = 0; i < parts.size(); ++i) wholes[i] = {i}, in[i] = i;
    for (const Pair& pair : pairs) {
        const size_t a = in[pair.a], b = in[pair.b];
        if (a == b) continue;
        const bool all = std::ranges::all_of(wholes[a], [&](size_t p) { return std::ranges::all_of(wholes[b], [&](size_t q) { return fits(p, q); }); });
        if (!all) continue;
        for (const size_t q : wholes[b]) wholes[a].push_back(q), in[q] = a;
        wholes[b].clear();
    }
    std::unordered_map<int16_t, int16_t> out;
    for (const auto& whole : wholes) {
        int16_t lead = 0x7FFF;
        for (const size_t p : whole) lead = std::min(lead, parts[p].id);
        for (const size_t p : whole) out[parts[p].id] = lead;
    }
    return out;
}

std::unordered_map<uint32_t, std::vector<int16_t>> load_person_data(const DbpfPackage& neighborhood)
{
    std::unordered_map<uint32_t, std::vector<int16_t>> out;
    for_each_sim_description(neighborhood, [&](uint16_t, uint32_t guid, std::vector<int16_t> values) { out[guid] = std::move(values); });
    return out;
}

std::unordered_map<uint32_t, uint16_t> load_neighbor_ids(const DbpfPackage& neighborhood)
{
    std::unordered_map<uint32_t, uint16_t> out;
    for_each_sim_description(neighborhood, [&](uint16_t instance, uint32_t guid, std::vector<int16_t>) { out[guid] = instance; });
    return out;
}

std::unordered_map<uint16_t, std::vector<std::pair<uint16_t, Relationship>>> load_relationships(const DbpfPackage& neighborhood)
{
    std::unordered_map<uint16_t, std::vector<std::pair<uint16_t, Relationship>>> out;
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::SimRelationship) continue;
        std::string error;
        const auto data = neighborhood.read(e, error);
        // A version, a count, then that many values: daily, the state bits, lifetime, ...
        if (!data || data->size() < 8 + 3 * 4) continue;
        int32_t v[5]{};
        std::memcpy(v, data->data(), sizeof(v));
        if (v[1] < 3) continue;
        Relationship r;
        r.daily = v[2];
        r.flags = static_cast<uint32_t>(v[3]) & 0xFFFF;
        r.lifetime = v[4];
        if (v[1] >= 4 && data->size() >= 8 + 4 * 4) {
            int32_t tie = 0;
            std::memcpy(&tie, data->data() + 8 + 3 * 4, 4);
            r.family = tie;
        }
        // The instance holds both Sims' neighbor ids: from (high), to (low).
        out[static_cast<uint16_t>(e.key.instance >> 16)].emplace_back(static_cast<uint16_t>(e.key.instance & 0xFFFF), r);
    }
    return out;
}

bool update_person_data_from_lot(const DbpfPackage& lot, uint16_t id, std::vector<int16_t>& data, std::array<float, 16>* motives)
{
    if (data.size() < 8 || std::all_of(data.begin() + 2, data.begin() + 8, [](int16_t v) { return v == 0; })) return false;
    const DbpfEntry* entry = nullptr;
    for (const auto& e : lot.entries()) {
        if (e.key.type == type_ids::PersonState && e.key.instance == id) entry = &e;
    }
    if (!entry) return false;
    std::string error;
    const auto pers = lot.read(*entry, error);
    if (!pers) return false;
    // Personality: person data 2 to 7.
    const uint8_t* key = reinterpret_cast<const uint8_t*>(data.data() + 2);
    const size_t key_size = 6 * 2, size = data.size() * 2;
    for (size_t at = 4; at + key_size <= pers->size(); ++at) {
        if (std::memcmp(pers->data() + at, key, key_size) != 0) continue;
        const size_t start = at - 4;
        if (start + size > pers->size()) return false;
        std::memcpy(data.data(), pers->data() + start, size);
        // Sixteen motive floats sit just before the person data.
        if (motives && start >= 64) {
            std::memcpy(motives->data(), pers->data() + start - 64, 64);
            for (float& m : *motives) {
                if (!std::isfinite(m) || m < -100.5f || m > 100.5f) m = 0;
            }
        }
        return true;
    }
    return false;
}

std::optional<int64_t> family_funds(const DbpfPackage& neighborhood, uint32_t lot_instance)
{
    // "IMAF", version, a word, the lot, the name's string, the money, ...
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::Family) continue;
        std::string error;
        const auto data = neighborhood.read(e, error);
        if (!data || data->size() < 24 || std::memcmp(data->data(), "IMAF", 4) != 0) continue;
        uint32_t lot = 0, funds = 0;
        std::memcpy(&lot, data->data() + 12, 4);
        std::memcpy(&funds, data->data() + 20, 4);
        if (lot == lot_instance && lot != 0) return static_cast<int64_t>(funds);
    }
    return std::nullopt;
}

std::optional<uint32_t> family_on_lot(const DbpfPackage& neighborhood, uint32_t lot_instance)
{
    if (lot_instance == 0) return std::nullopt;
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::Family || e.key.instance == 0 || e.key.instance >= 0x7F00) continue;
        std::string error;
        const auto data = neighborhood.read(e, error);
        if (!data || data->size() < 16 || std::memcmp(data->data(), "IMAF", 4) != 0) continue;
        uint32_t lot = 0;
        std::memcpy(&lot, data->data() + 12, 4);
        if (lot == lot_instance) return e.key.instance;
    }
    return std::nullopt;
}

std::vector<uint32_t> family_members(const DbpfPackage& neighborhood, uint32_t lot_instance)
{
    if (lot_instance == 0) return {};
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::Family) continue;
        // Townies' and other unplayable households (0x7F00 and up) live nowhere.
        if (e.key.instance == 0 || e.key.instance >= 0x7F00) continue;
        std::string error;
        const auto data = neighborhood.read(e, error);
        if (!data) continue;
        const auto household = parse_household(*data);
        if (household && static_cast<uint32_t>(household->lot) == lot_instance) return household->members;
    }
    return {};
}

} // namespace genie
