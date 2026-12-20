#include "test_framework.h"

#include "content/family_ties.h"

#include <algorithm>
#include <cstring>

using namespace genie;

namespace {

// A family ties record built as the game writes it.
struct Writer {
    std::vector<uint8_t> bytes;
    template <typename T>
    void put(T v)
    {
        const size_t at = bytes.size();
        bytes.resize(at + sizeof(T));
        std::memcpy(bytes.data() + at, &v, sizeof(T));
    }
    void sim(uint16_t id, std::vector<std::pair<uint32_t, uint16_t>> ties)
    {
        put(id);
        put(uint32_t{1});
        put(static_cast<uint32_t>(ties.size()));
        for (auto [kind, other] : ties) {
            put(kind);
            put(other);
        }
    }
};

// Daniel Pleasant's family as Pleasantview has it: his grandparents (Les,
// Kynda, Marshall, Melinda), parents (Jeff, Diane), sister Jennifer and her
// husband John and daughter Lucy, his wife Mary-Sue and her parents Herb and
// Coral, and their twins Angela and Lilith.
enum : uint16_t { Daniel = 17, MarySue = 18, Angela = 19, Lilith = 20, Jennifer = 10, John = 7, Lucy = 48, Jeff = 58, Diane = 59,
    Les = 60, Kynda = 61, Marshall = 62, Melinda = 63, Herb = 31, Coral = 30 };

std::vector<uint8_t> pleasants()
{
    Writer w;
    w.put(uint32_t{1});
    w.put(uint32_t{15});
    w.sim(Daniel, {{0, Jeff}, {1, Diane}, {2, MarySue}, {3, Jennifer}, {4, Angela}, {4, Lilith}});
    w.sim(MarySue, {{0, Herb}, {1, Coral}, {2, Daniel}, {4, Angela}, {4, Lilith}});
    w.sim(Angela, {{0, Daniel}, {1, MarySue}, {3, Lilith}});
    w.sim(Lilith, {{0, Daniel}, {1, MarySue}, {3, Angela}});
    w.sim(Jennifer, {{0, Jeff}, {1, Diane}, {2, John}, {3, Daniel}, {4, Lucy}});
    w.sim(John, {{2, Jennifer}, {4, Lucy}});
    w.sim(Lucy, {{0, John}, {1, Jennifer}});
    w.sim(Jeff, {{0, Les}, {1, Kynda}, {2, Diane}, {4, Daniel}, {4, Jennifer}});
    w.sim(Diane, {{0, Marshall}, {1, Melinda}, {2, Jeff}, {4, Daniel}, {4, Jennifer}});
    w.sim(Les, {{2, Kynda}, {4, Jeff}});
    w.sim(Kynda, {{2, Les}, {4, Jeff}});
    w.sim(Marshall, {{2, Melinda}, {4, Diane}});
    w.sim(Melinda, {{2, Marshall}, {4, Diane}});
    w.sim(Herb, {{2, Coral}, {4, MarySue}});
    w.sim(Coral, {{2, Herb}, {4, MarySue}});
    return w.bytes;
}

const FamilyTreeLayout::Node* node(const FamilyTreeLayout& l, uint16_t id)
{
    for (const auto& n : l.nodes) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

} // namespace

TEST_CASE("family ties: the record's parents, spouse, brothers and sisters and children")
{
    const auto ties = parse_family_ties(pleasants());
    CHECK(ties.size() == 15);
    const FamilyTies& d = ties.at(Daniel);
    CHECK((d.parents == std::vector<uint16_t>{Jeff, Diane}));
    CHECK((d.spouses == std::vector<uint16_t>{MarySue}));
    CHECK((d.siblings == std::vector<uint16_t>{Jennifer}));
    CHECK((d.children == std::vector<uint16_t>{Angela, Lilith}));
    // A record cut short keeps the Sims read whole.
    auto cut = pleasants();
    cut.resize(cut.size() - 3);
    CHECK(parse_family_ties(cut).size() == 15);
    CHECK(parse_family_ties({}).empty());
}

TEST_CASE("family ties: the tree around a Sim lays out as the game's does")
{
    std::unordered_map<uint32_t, uint16_t> ids;
    std::unordered_map<uint32_t, std::vector<int16_t>> people;
    std::unordered_map<uint32_t, std::filesystem::path> characters;
    for (uint16_t id : {Daniel, MarySue, Angela, Lilith, Jennifer, John, Lucy, Jeff, Diane, Les, Kynda, Marshall, Melinda, Herb, Coral}) {
        const uint32_t guid = 0x1000u + id;
        ids[guid] = id;
        std::vector<int16_t> pd(170, 0);
        pd[68] = (id == Jeff || id == Les) ? 1 : 0;
        people[guid] = pd;
        characters[guid] = std::filesystem::path("N001_User" + std::to_string(id) + ".package");
    }
    const FamilyGraph graph = build_family_graph(parse_family_ties(pleasants()), ids, people, characters);
    CHECK(graph.sim(Jeff)->dead);
    CHECK(!graph.sim(Daniel)->dead);
    CHECK(graph.find("N001_User17.package") == std::optional<uint16_t>(Daniel));

    const FamilyTreeLayout l = lay_out_family_tree(graph, Daniel);
    // Grandparents, parents, Daniel's row and the twins: 11 Sims in four rows.
    CHECK(l.nodes.size() == 11);
    CHECK(l.top_row == -2);
    CHECK(l.bottom_row == 1);
    CHECK(node(l, Daniel)->focus);
    CHECK(node(l, Daniel)->x == 0);
    CHECK(node(l, Jennifer)->row == 0);
    CHECK(node(l, Jennifer)->x < 0);   // his sister on his left
    CHECK(node(l, MarySue)->x > 0);    // his wife on his right
    CHECK(node(l, Jeff)->row == -1);
    CHECK(node(l, Les)->row == -2);
    // Each parent under their own parents, the grandparents side by side.
    CHECK(node(l, Jeff)->x == (node(l, Les)->x + node(l, Kynda)->x) / 2);
    CHECK(node(l, Diane)->x == (node(l, Marshall)->x + node(l, Melinda)->x) / 2);
    CHECK(node(l, Kynda)->x + 1 == node(l, Marshall)->x);
    // The twins under Daniel and Mary-Sue.
    CHECK(node(l, Angela)->row == 1);
    CHECK(node(l, Angela)->x + node(l, Lilith)->x == node(l, Daniel)->x + node(l, MarySue)->x);
    // "...": Jennifer's husband and daughter and Mary-Sue's parents aren't shown; nobody else has more.
    CHECK(node(l, Jennifer)->more);
    CHECK(node(l, MarySue)->more);
    CHECK(!node(l, Daniel)->more);
    CHECK(!node(l, Jeff)->more);
    CHECK(!node(l, Angela)->more);
    CHECK(!node(l, John));
    // The lines: grandparents to each parent, parents to Daniel and Jennifer, Daniel and Mary-Sue to the twins.
    CHECK(l.broods.size() == 4);
    CHECK(l.couples.empty());
    bool siblings = false;
    for (const auto& b : l.broods) siblings = siblings || (b.parents.size() == 2 && b.children.size() == 2 && l.nodes[b.children[1]].id == Daniel);
    CHECK(siblings);

    // Around Lucy: her parents above, their parents not known, a lone row.
    const FamilyTreeLayout lucy = lay_out_family_tree(graph, Lucy);
    CHECK(lucy.top_row == -2); // Jennifer's parents
    CHECK(node(lucy, John)->row == -1);
    CHECK(node(lucy, Jennifer)->more); // her brother Daniel
}
