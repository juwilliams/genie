#include "test_framework.h"

#include "content/wants.h"

#include <cstdio>
#include <string>
#include <tuple>

using namespace genie;

namespace {

std::string want_xml(uint32_t id, const char* name, int score)
{
    char buf[1024];
    std::snprintf(buf, sizeof buf,
        "<?xml version=\"1.0\"?><XWNT version=\"5\"><cGZPropertySetString>"
        "<AnyUint32 key=\"id\" type=\"0xeb61e4f7\">0x%08x</AnyUint32>"
        "<AnyString key=\"nodeText\" type=\"0x0b8bea18\">%s</AnyString>"
        "<AnyString key=\"folder\" type=\"0x0b8bea18\">Test</AnyString>"
        "<AnyString key=\"level\" type=\"0x0b8bea18\">Transitory</AnyString>"
        "<AnySint32 key=\"score\" type=\"0x0c264712\">%d</AnySint32>"
        "<AnyUint32 key=\"stringSet\" type=\"0xeb61e4f7\">7</AnyUint32>"
        "<AnyString key=\"objectType\" type=\"0x0b8bea18\">None</AnyString>"
        "</cGZPropertySetString></XWNT>",
        id, name, score);
    return buf;
}

// A node: `aspiration` limits it to Sims with that aspiration (superZero).
std::string node_xml(uint32_t want, bool visible, const char* aspiration, const std::string& children)
{
    std::string s = "<wantNode key=\"node\"><cGZPropertySetString>";
    char buf[256];
    std::snprintf(buf, sizeof buf, "<AnyUint32 key=\"wantId\" type=\"0xeb61e4f7\">0x%08x</AnyUint32>", want);
    s += buf;
    s += std::string("<AnyBoolean key=\"visible\" type=\"0xcba908e1\">") + (visible ? "True" : "False") + "</AnyBoolean>";
    s += "<AnySint32 key=\"lifetime\" type=\"0x0c264712\">0</AnySint32>"
         "<AnySint32 key=\"minScore\" type=\"0x0c264712\">10</AnySint32>"
         "<AnySint32 key=\"maxScore\" type=\"0x0c264712\">100</AnySint32>"
         "</cGZPropertySetString>";
    if (aspiration) {
        s += std::string("<ads key=\"aspiration\" weight=\"17\" superZero=\"True\" locked=\"False\">"
                         "<bool key=\"") + aspiration + "\" value=\"True\" /></ads>";
    }
    if (!children.empty()) s += "<children>" + children + "</children>";
    s += "</wantNode>";
    return s;
}

constexpr uint32_t kMeet = 0x11111111, kKiss = 0x22222222, kRejected = 0x33333333, kStudy = 0x44444444;

WantLibrary test_library()
{
    WantLibrary lib;
    std::string e;
    for (auto [id, name, score] : {std::tuple{want_ids::NeverSatisfied, "never", 0}, std::tuple{kMeet, "Meet", 1000},
             std::tuple{kKiss, "Kiss", 2000}, std::tuple{kRejected, "Rejected", -750}, std::tuple{kStudy, "Study", 500}}) {
        auto d = WantLibrary::parse_definition(want_xml(id, name, score), e);
        CHECK(d.has_value());
        if (d) lib.add_definition(*d);
    }
    // Meeting someone opens up kissing them: a want path.
    const std::string kids = node_xml(kMeet, true, "Romance", node_xml(kKiss, true, "Romance", "")) +
        node_xml(kRejected, true, "Romance", "") + node_xml(kStudy, true, "Knowledge", "");
    std::string tree = "<?xml version=\"1.0\"?><tree version=\"6\"><cGZPropertySetString>"
                       "<AnyUint32 key=\"id\" type=\"0xeb61e4f7\">0x2dc7c4ed</AnyUint32></cGZPropertySetString>";
    tree += node_xml(want_ids::NeverSatisfied, false, nullptr, kids);
    tree.replace(tree.find("key=\"node\""), 10, "key=\"root\"");
    tree += "</tree>";
    lib.add_tree(tree);
    return lib;
}

bool has(const SimWants& w, uint32_t want)
{
    for (const auto& s : w.wants) if (s.want == want) return true;
    for (const auto& s : w.fears) if (s.want == want) return true;
    return false;
}

} // namespace

TEST_CASE("wants_parse_definitions_and_trees")
{
    const WantLibrary lib = test_library();
    CHECK(lib.find(kMeet) != nullptr);
    CHECK(lib.find(kMeet)->score == 1000);
    CHECK(lib.find(kMeet)->string_set == 7);
    CHECK(lib.nodes().size() == 5);
    CHECK(lib.nodes()[0].want == want_ids::NeverSatisfied);
    CHECK(!lib.nodes()[0].visible);
    CHECK(lib.nodes()[0].children.size() == 3);
    CHECK(lib.nodes_of(kKiss).size() == 1);
    CHECK(lib.nodes()[static_cast<size_t>(lib.nodes_of(kKiss)[0])].parent == lib.nodes_of(kMeet)[0]);
}

TEST_CASE("wants_roll_by_aspiration_and_follow_paths")
{
    const WantLibrary lib = test_library();
    WantProfile romance;
    romance.aspiration = 1; // Romance
    SimWants w;
    w.begin(lib, romance, {}, 0);
    CHECK(has(w, kMeet));
    CHECK(has(w, kRejected));
    CHECK(!has(w, kStudy)); // a Knowledge want
    CHECK(!has(w, kKiss));  // not until they've met someone
    CHECK(w.fears[0].points < 0);

    const double before = w.meter;
    WantEvent met;
    met.want = kMeet;
    auto out = w.handle(lib, romance, met, 1);
    CHECK(out.size() == 1);
    CHECK(out.size() == 1 && out[0].points == 1000 && !out[0].fear);
    CHECK(w.meter > before);
    CHECK(has(w, kKiss)); // the want path opened

    WantEvent rejected;
    rejected.want = kRejected;
    const double after = w.meter;
    out = w.handle(lib, romance, rejected, 2);
    CHECK(out.size() == 1 && out[0].fear && out[0].points < 0);
    CHECK(w.meter < after);
}

TEST_CASE("wants_ask_the_games_own_check")
{
    WantLibrary lib = test_library();
    for (const uint32_t id : {kMeet, kRejected}) {
        WantDefinition d = *lib.find(id);
        d.check = "CT - Test - Something";
        lib.add_definition(d);
    }
    WantProfile romance;
    romance.aspiration = 1;
    int asked = 0;
    romance.check = [&](const WantDefinition& want, uint32_t) -> std::optional<bool> {
        ++asked;
        if (want.guid == kMeet) return false;
        return std::nullopt; // can't tell: no objection
    };
    SimWants w;
    w.begin(lib, romance, {}, 0);
    CHECK(asked > 0);
    CHECK(!has(w, kMeet));
    CHECK(has(w, kRejected));
}

TEST_CASE("wants_ages_from_the_scripts_life_stage")
{
    CHECK(want_age::from_stage(1) == want_age::Baby);
    CHECK(want_age::from_stage(2) == want_age::Toddler);
    CHECK(want_age::from_stage(3) == want_age::Child);
    CHECK(want_age::from_stage(16) == want_age::Teen);
    CHECK(want_age::from_stage(19) == want_age::Adult);
    CHECK(want_age::from_stage(51) == want_age::Elder);
    CHECK(want_age::from_stage(0) == 0);
}

TEST_CASE("wants_locks_survive_rerolls")
{
    const WantLibrary lib = test_library();
    WantProfile romance;
    romance.aspiration = 1;
    SimWants w;
    w.begin(lib, romance, {}, 0);
    size_t at = 0;
    while (at < w.wants.size() && w.wants[at].empty()) ++at;
    CHECK(at < w.wants.size());
    if (at == w.wants.size()) return;
    const uint32_t held = w.wants[at].want;
    CHECK(w.toggle_lock(false, at));
    CHECK(!w.toggle_lock(true, 0)); // one lock in the base game
    w.reroll(lib, romance, 1);
    CHECK(w.wants[at].want == held);
    CHECK(w.wants[at].locked);
    CHECK(w.toggle_lock(false, at)); // let go
    CHECK(w.locks_used() == 0);
}

TEST_CASE("wants_meter_maps_to_person_data")
{
    const std::array<int, 7> adult{0, 600, 1200, 2400, 4800, 7800, 12000};
    CHECK(SimWants::to_person_data(adult, 0) == -1000);
    CHECK(SimWants::to_person_data(adult, 12000) == 1000);
    for (int v : {-1000, -500, 0, 333, 1000}) {
        const int back = SimWants::to_person_data(adult, SimWants::from_person_data(adult, v));
        CHECK(back >= v - 1 && back <= v + 1);
    }
}

TEST_CASE("wants_about_sims_fit_the_relationship")
{
    WantDefinition kiss;
    kiss.guid = 0x2da69c2e;
    kiss.name = "Have Very First Kiss with";
    kiss.folder = "Social_Romantic";
    kiss.subject = WantDefinition::Subject::Sim;
    kiss.check = "CT - Test - First Kiss";
    WantDefinition meet = kiss;
    meet.guid = 0x0d9acdbc;
    meet.name = "Meet";
    meet.folder = "Social_NonRomantic";
    meet.check = "CT - Test - Meet Someone";
    WantDefinition friends = meet;
    friends.guid = 0xcddf33d0;
    friends.name = "Be Friends";
    friends.check = "CT - Test - Be Friends";

    WantDefinition baby = kiss;
    baby.folder = "Family";
    baby.name = "Have Child (fear)";
    baby.check = "CT - Test - Have Child";

    WantProfile adult;
    adult.age = want_age::Adult;
    WantProfile::Known sister{1, 40, 0x8000, 3, want_age::Adult, true};
    WantProfile::Known neighbour{2, 40, 0x8000, 0, want_age::Adult, true};
    WantProfile::Known teen{3, 40, 0x8000, 0, want_age::Teen, true};
    WantProfile::Known stranger{4, 0, 0, 0, 0, false};
    WantProfile::Known friend_{5, 60, 0x8010, 0, want_age::Adult, true};
    CHECK(!SimWants::fits(kiss, adult, sister));
    CHECK(SimWants::fits(kiss, adult, neighbour));
    CHECK(!SimWants::fits(baby, adult, sister));
    CHECK(SimWants::fits(baby, adult, neighbour));
    CHECK(!SimWants::fits(kiss, adult, teen));
    CHECK(!SimWants::fits(kiss, adult, stranger));
    CHECK(SimWants::fits(meet, adult, stranger));
    CHECK(!SimWants::fits(meet, adult, neighbour));
    CHECK(SimWants::fits(friends, adult, neighbour));
    CHECK(!SimWants::fits(friends, adult, friend_));
    WantProfile child;
    child.age = want_age::Child;
    CHECK(!SimWants::fits(kiss, child, neighbour));
}
