#include "content/family_ties.h"

#include "core/log.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <string>

namespace genie {
namespace {

template <typename T>
bool read_at(std::span<const uint8_t> data, size_t& at, T& out)
{
    if (at + sizeof(T) > data.size()) return false;
    std::memcpy(&out, data.data() + at, sizeof(T));
    at += sizeof(T);
    return true;
}

// Person data 68: set once the Sim has died (the ghosts and the long dead
// grandparents the neighbourhoods start with).
constexpr size_t kDeadData = 68;

} // namespace

std::unordered_map<uint16_t, FamilyTies> parse_family_ties(std::span<const uint8_t> data)
{
    std::unordered_map<uint16_t, FamilyTies> out;
    size_t at = 0;
    uint32_t version = 0, count = 0;
    if (!read_at(data, at, version) || !read_at(data, at, count)) return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t id = 0;
        uint32_t flag = 0, ties = 0;
        if (!read_at(data, at, id) || !read_at(data, at, flag) || !read_at(data, at, ties)) break;
        FamilyTies& f = out[id];
        // Kept in order of kind, so the first parent (0) comes before the second (1).
        std::vector<std::pair<uint32_t, uint16_t>> list;
        for (uint32_t t = 0; t < ties; ++t) {
            uint32_t kind = 0;
            uint16_t other = 0;
            if (!read_at(data, at, kind) || !read_at(data, at, other)) return out;
            list.emplace_back(kind, other);
        }
        std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [kind, other] : list) {
            auto add = [&](std::vector<uint16_t>& v) {
                if (other != id && std::find(v.begin(), v.end(), other) == v.end()) v.push_back(other);
            };
            switch (kind) {
            case 0:
            case 1: add(f.parents); break;
            case 2: add(f.spouses); break;
            case 3: add(f.siblings); break;
            case 4: add(f.children); break;
            default: break;
            }
        }
    }
    return out;
}

std::unordered_map<uint16_t, FamilyTies> load_family_ties(const DbpfPackage& neighborhood)
{
    for (const auto& e : neighborhood.entries()) {
        if (e.key.type != type_ids::FamilyTies) continue;
        std::string error;
        if (const auto data = neighborhood.read(e, error)) return parse_family_ties(*data);
        log::warn("Family ties unreadable: {}", error);
    }
    return {};
}

std::optional<uint16_t> FamilyGraph::find(const std::filesystem::path& character) const
{
    if (character.empty()) return std::nullopt;
    for (const auto& [id, s] : sims) {
        if (s.character == character) return id;
    }
    return std::nullopt;
}

const FamilyGraph::Sim* FamilyGraph::sim(uint16_t id) const
{
    const auto it = sims.find(id);
    return it == sims.end() ? nullptr : &it->second;
}

FamilyGraph build_family_graph(std::unordered_map<uint16_t, FamilyTies> ties, const std::unordered_map<uint32_t, uint16_t>& neighbor_ids,
    const std::unordered_map<uint32_t, std::vector<int16_t>>& person_data,
    const std::unordered_map<uint32_t, std::filesystem::path>& characters)
{
    FamilyGraph g;
    for (auto& [id, t] : ties) g.sims[id].ties = std::move(t);
    for (const auto& [guid, id] : neighbor_ids) {
        FamilyGraph::Sim& s = g.sims[id];
        if (auto c = characters.find(guid); c != characters.end()) s.character = c->second;
        if (auto p = person_data.find(guid); p != person_data.end() && p->second.size() > kDeadData) s.dead = p->second[kDeadData] != 0;
    }
    return g;
}

FamilyTreeLayout lay_out_family_tree(const FamilyGraph& graph, uint16_t focus, int ancestor_levels, int descendant_levels)
{
    FamilyTreeLayout out;
    std::unordered_map<uint16_t, size_t> placed;
    auto known = [&](const std::vector<uint16_t>& ids) {
        std::vector<uint16_t> v;
        for (uint16_t id : ids) {
            if (graph.sim(id)) v.push_back(id);
        }
        return v;
    };
    auto ties = [&](uint16_t id) -> const FamilyTies& {
        static const FamilyTies none;
        const FamilyGraph::Sim* s = graph.sim(id);
        return s ? s->ties : none;
    };
    // A Sim's node, or nothing when they're in the tree already (a Sim
    // related two ways shows once).
    auto add = [&](uint16_t id, int row, float x) -> std::optional<size_t> {
        if (placed.contains(id)) return std::nullopt;
        placed[id] = out.nodes.size();
        out.nodes.push_back({id, row, x, false, false});
        return out.nodes.size() - 1;
    };

    // Ancestors: each Sim's parents centred over them, as wide as their own parents need.
    std::function<float(uint16_t, int)> up_width = [&](uint16_t id, int level) -> float {
        const auto parents = known(ties(id).parents);
        if (level >= ancestor_levels || parents.empty()) return 1;
        float w = 0;
        for (uint16_t p : parents) w += up_width(p, level + 1);
        return std::max(1.0f, w);
    };
    std::function<void(uint16_t, int, float)> place_up = [&](uint16_t id, int level, float cx) {
        if (level >= ancestor_levels) return;
        const auto parents = known(ties(id).parents);
        float total = 0;
        for (uint16_t p : parents) total += up_width(p, level + 1);
        float start = cx - total / 2;
        for (uint16_t p : parents) {
            const float w = up_width(p, level + 1), px = start + w / 2;
            if (add(p, -(level + 1), px)) place_up(p, level + 1, px);
            start += w;
        }
    };
    // Descendants: each Sim's children centred under them (or under them and their spouse).
    std::function<float(uint16_t, int)> down_width = [&](uint16_t id, int level) -> float {
        const auto kids = known(ties(id).children);
        if (level >= descendant_levels || kids.empty()) return 1;
        float w = 0;
        for (uint16_t k : kids) w += down_width(k, level + 1);
        return std::max(1.0f, w);
    };
    std::function<void(uint16_t, int, float)> place_down = [&](uint16_t id, int level, float cx) {
        if (level >= descendant_levels) return;
        const auto kids = known(ties(id).children);
        float total = 0;
        for (uint16_t k : kids) total += down_width(k, level + 1);
        float start = cx - total / 2;
        for (uint16_t k : kids) {
            const float w = down_width(k, level + 1), kx = start + w / 2;
            if (add(k, level + 1, kx)) place_down(k, level + 1, kx);
            start += w;
        }
    };

    add(focus, 0, 0);
    out.nodes.front().focus = true;
    // Their row: brothers and sisters to the left, the spouse to the right.
    const auto siblings = known(ties(focus).siblings), spouses = known(ties(focus).spouses);
    for (size_t i = 0; i < siblings.size(); ++i) add(siblings[i], 0, -static_cast<float>(siblings.size() - i));
    const bool spouse = !spouses.empty() && add(spouses.front(), 0, 1).has_value();
    place_up(focus, 0, 0);
    place_down(focus, 0, spouse ? 0.5f : 0.0f);

    // Who's whose: each Sim with the parents shown in the row above, grouped
    // by those parents.
    for (size_t c = 0; c < out.nodes.size(); ++c) {
        std::vector<size_t> parents;
        for (uint16_t p : ties(out.nodes[c].id).parents) {
            if (auto it = placed.find(p); it != placed.end() && out.nodes[it->second].row == out.nodes[c].row - 1) parents.push_back(it->second);
        }
        if (parents.empty()) continue;
        std::sort(parents.begin(), parents.end(), [&](size_t a, size_t b) { return out.nodes[a].x < out.nodes[b].x; });
        auto brood = std::find_if(out.broods.begin(), out.broods.end(), [&](const auto& b) { return b.parents == parents; });
        if (brood == out.broods.end()) brood = out.broods.insert(out.broods.end(), {parents, {}});
        brood->children.push_back(c);
    }
    for (auto& b : out.broods) {
        std::sort(b.children.begin(), b.children.end(), [&](size_t a, size_t c) { return out.nodes[a].x < out.nodes[c].x; });
    }
    // The spouse with no children shown: still joined to the Sim.
    if (spouse) {
        const size_t s = placed[spouses.front()];
        const bool parents_together = std::any_of(out.broods.begin(), out.broods.end(), [&](const auto& b) {
            return std::find(b.parents.begin(), b.parents.end(), size_t{0}) != b.parents.end() &&
                   std::find(b.parents.begin(), b.parents.end(), s) != b.parents.end();
        });
        if (!parents_together) out.couples.emplace_back(0, s);
    }
    // "...": family the tree leaves out.
    for (auto& n : out.nodes) {
        const FamilyTies& t = ties(n.id);
        for (const auto* list : {&t.parents, &t.children, &t.siblings, &t.spouses}) {
            for (uint16_t id : *list) {
                if (graph.sim(id) && !placed.contains(id)) n.more = true;
            }
        }
        out.top_row = std::min(out.top_row, n.row);
        out.bottom_row = std::max(out.bottom_row, n.row);
        out.left = std::min(out.left, n.x);
        out.right = std::max(out.right, n.x);
    }
    return out;
}

} // namespace genie
