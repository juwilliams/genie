#pragma once

#include "content/resource_index.h"
#include "content/string_table.h"

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace genie {

// The game's wants and fears, from its own files (TSData/Res/Wants and
// TSData/Res/Text/Wants.package):
//
//  * a want's definition (XWNT, 0xED7D7B4D): its name, icons, text (a STR#
//    of the wants' text package by its "stringSet"), its points ("score";
//    negative for a fear), its level (Transitory, Power, Memorable) and what
//    it's about ("objectType": a Sim, an object, a skill, a career, a buy
//    catalog category) and whether it carries a number;
//  * the want trees (0x6D814AFE): what a Sim comes to want after what. Each
//    node names a want and, under it, the nodes that open up once it has
//    happened, for so many hours ("lifetime"). A node that isn't visible is a
//    trigger (an event or a state the game watches for); a visible one can be
//    rolled into the panel while it's open. Each node advertises a score
//    between its "minScore" and "maxScore" by how well the Sim matches its
//    ads (age, aspiration, personality, aspiration score, relationship with
//    the want's Sim, mood); an ad marked "superZero" rules the node out
//    when it doesn't match;
//  * the tuning (WantTuning.package): each life stage's aspiration level
//    thresholds, the buy catalog categories wants name, skills and careers.
namespace want_age {
inline constexpr uint32_t Baby = 1, Toddler = 2, Child = 4, Teen = 8, Adult = 16, Elder = 32;
// From the engine's life stage letters (b, p, c, t, a, e); 0 for another.
uint32_t from_letter(char age);
// The same from the scripts' life stage (person data 58): 1 baby, 2 toddler,
// 3 child, 16 teen, 19 adult, 51 elder.
uint32_t from_stage(int stage);
} // namespace want_age

namespace want_aspiration {
// The tree's aspiration names, by the game's aspiration flags (person data 46).
inline constexpr uint32_t Romance = 1, Family = 2, Fortune = 4, Popularity = 16, Knowledge = 32, GrowUp = 64;
} // namespace want_aspiration

namespace want_trait {
// The ten personality poles the trees advertise to, as bits.
inline constexpr uint32_t Mean = 1, Nice = 2, Sloppy = 4, Neat = 8, Shy = 16, Outgoing = 32, Lazy = 64, Active = 128,
                          Playful = 256, Serious = 512;
} // namespace want_trait

// Some of the game's want GUIDs the engine fires itself.
namespace want_ids {
inline constexpr uint32_t IsBorn = 0xad9acd9a, NeverSatisfied = 0x8e191e36;
inline constexpr uint32_t BecomeToddler = 0xcdc2132e, BecomeChild = 0xedbce567, BecomeTeen = 0xedbce581,
                          BecomeAdult = 0x6dbce593, BecomeElder = 0x4dbce5b5;
inline constexpr uint32_t CasBorn = 0x0de34371, CasSingle = 0x6de498c5, CasChildless = 0x0de498f3, CasOnlyChild = 0x2de4994b;
inline constexpr uint32_t CasSimIsToddler = 0x4de487ec, CasSimIsChild = 0x4de48801, CasSimIsTeen = 0x4de4880e,
                          CasSimIsAdult = 0x6de4881a, CasSimIsElder = 0x6de48829;
inline constexpr uint32_t Marry = 0x0d9acdd3, HaveChild = 0x6d9acddb;
inline constexpr uint32_t NeverMarried = 0xcddf2254, NeverHadChildren = 0x0ddf2211, NeverHadJob = 0x8ddf21ef,
                          NeverMaxedSkill = 0x2ddf2302, NeverBestFriend = 0x8ddf1fd0, NeverFriend = 0x0ddf1ef4,
                          NeverParty = 0xaddf2204, NeverFirstKiss = 0x4ddf21c7, NeverWooHoo = 0xeddf22dc;
inline constexpr uint32_t SixHours = 0x2def16d2, SevenDays = 0x0dfdc2d3, SleepMinAmount = 0x4def16f1;
inline constexpr uint32_t SatisfyHunger = 0x2dcd07d2, SatisfyComfort = 0xedcd07ea, SatisfyHygiene = 0x0dcd07db,
                          SatisfyBladder = 0xadcd07f2, SatisfyEnergy = 0x8dcd07c5, SatisfyFun = 0x0dcd0806,
                          SatisfySocial = 0xedcd0814;
inline constexpr uint32_t FundsAtLeast = 0xade89f3b, FundsLessThan = 0xcde89f8b;
inline constexpr uint32_t EarnAnyAmount = 0x2dfddeff, EarnAmount = 0x8db94ab5;
inline constexpr uint32_t BuyCategory = 0x2db90e51, BuyCategoryAny = 0x8ddf5cc9, BuyCategoryAtLeast = 0x6db90e8f,
                          BuyCategoryAtLeastAny = 0xcddf5d66, BuyCategoryLessThan = 0x0de8a6b9, OwnCategory = 0x2db95846,
                          OwnCategories = 0x2dbd0823;
inline constexpr uint32_t GainSkillPoint = 0x4db943e4, ReachSkillLevel = 0x2dca4468, MaxSkill = 0xeda6a4ea,
                          LoseSkillPoint = 0x0dbb9f82, MaxAllSkills = 0x6daaa68e;
} // namespace want_ids

struct WantDefinition {
    uint32_t guid = 0;
    std::string name;   // the designers' name ("Buy a $category")
    std::string folder; // "Money", "Objects", "Triggers", ...
    enum class Level { Transitory, Power, Memorable } level = Level::Transitory;
    int score = 0;      // aspiration points; negative for a fear
    uint32_t primary_icon = 0, secondary_icon = 0; // images in ui.package's group 0x499DB772
    uint32_t string_set = 0;                       // STR# instance in the wants' text package
    enum class Subject { None, Sim, Guid, Skill, Career, Category } subject = Subject::None;
    bool has_number = false;
    int multiplier = 1;
    enum class Compare { None, Equals, AtLeast, LessThan } compare = Compare::None;
    bool deprecated = false;
    std::string check; // the game's check tree for it ("CT - Generic Test - Romance Capable?")
};

// One of a node's ads. For a list ad (age, aspiration, personality) `mask`
// holds the values it advertises to; for a range ad, min..max.
struct WantAd {
    int weight = 0;
    bool required = false; // "superZero": no match, no score
    uint32_t mask = 0;
    int min = -100, max = 100;
};

struct WantNode {
    uint32_t want = 0;    // the definition's GUID
    uint32_t tree = 0;    // its tree's id
    int parent = -1;      // in WantLibrary::nodes()
    std::vector<int> children;
    bool visible = false; // shown as a want or a fear (else a trigger)
    int lifetime = 0;     // hours it stays open once its parent happened; 0 for good
    bool regenerate = false;
    std::optional<int> score_override;
    uint32_t object_field = 0;  // a category id, an object GUID or a skill, as the want's subject says
    uint32_t integer_field = 0; // the want's number ("Earn §$int")
    bool inherit_subject = false; // about the Sim the event before it was about
    int min_score = 0, max_score = 100;
    WantAd age, aspiration, personality, aspiration_score, relationship, mood;
};

struct WantCategory {
    uint32_t id = 0;
    std::string name;
    uint32_t primary_icon = 0, secondary_icon = 0;
};

class WantLibrary {
public:
    // Reads every want, tree and the tuning the resource index holds.
    bool load(const ResourceIndex& resources, std::string& error);
    bool loaded() const { return !m_definitions.empty() && !m_nodes.empty(); }

    // Parsers, exposed for tests: an XWNT, a tree, the tuning.
    static std::optional<WantDefinition> parse_definition(std::string_view xml, std::string& error);
    // Appends the tree's nodes to `nodes` (parents before children).
    static bool parse_tree(std::string_view xml, std::vector<WantNode>& nodes, std::string& error);
    bool parse_tuning(std::string_view xml, std::string& error);
    void add_definition(WantDefinition d) { m_definitions[d.guid] = std::move(d); }
    void add_tree(std::string_view xml)
    {
        std::string e;
        parse_tree(xml, m_nodes, e);
        index();
    }

    const WantDefinition* find(uint32_t guid) const;
    const std::vector<WantNode>& nodes() const { return m_nodes; }
    const std::vector<int>& nodes_of(uint32_t want) const;
    const WantCategory* category(uint32_t id) const;
    const std::vector<WantCategory>& categories() const { return m_categories; }
    // Skills by their person data index (9 cleaning, 10 cooking, ...).
    const std::map<int, std::string>& skills() const { return m_skills; }
    const std::map<uint32_t, std::string>& careers() const { return m_careers; }
    // A life stage's aspiration thresholds, low to high: rock bottom, severe
    // failure, neutral, bronze, silver, gold, perfect (platinum).
    std::array<int, 7> levels(uint32_t age) const;
    // A want's points: the node's own if it has them, else the definition's,
    // else its number times its multiplier.
    int points(const WantNode& node, uint32_t integer) const;

private:
    void index();
    std::unordered_map<uint32_t, WantDefinition> m_definitions;
    std::vector<WantNode> m_nodes;
    std::unordered_map<uint32_t, std::vector<int>> m_by_want;
    std::vector<WantCategory> m_categories;
    std::map<int, std::string> m_skills;
    std::map<uint32_t, std::string> m_careers;
    std::map<uint32_t, std::array<int, 7>> m_levels; // by want_age bit
};

// The wants' text: each want's STR# in TSData/Res/Text/Wants.package
// (0 the men's name, 1 the women's, 2 a short name, 3 the description), and
// each buy category's name ("a High Chair", "High Chairs") by its id.
class WantText {
public:
    bool load(const ResourceIndex& resources, std::string& error);
    // Entry `index` of a STR#, in `language` (falling back to English).
    std::string get(uint32_t table, size_t index, uint8_t language) const;

private:
    std::unordered_map<uint32_t, StringTable> m_tables;
};

// The want catalog categories (WantTuning's 10000..10052) an object belongs
// to, from its names (its definition's and its model's, which say what it is:
// "bedDoubleCheap", "chairDiningMission") and its Build mode type.
std::vector<uint32_t> want_categories(std::string_view names, uint16_t build_type, uint16_t build_subsort);

// What happened, for wants: the want's GUID and what it was about.
struct WantEvent {
    uint32_t want = 0;
    uint32_t sim = 0;    // the other Sim's GUID (0 for none)
    uint32_t object = 0; // an object's GUID, or a skill (its person data index)
    std::vector<uint32_t> categories; // the buy categories of an object bought
    int32_t number = 0;  // money, a level, a price
    bool silent = false; // only moves the trees on (the game's "set" events): no points
};

// What the wants are rolled for: who the Sim is now.
struct WantProfile {
    uint32_t age = want_age::Adult;
    uint32_t aspiration = 0;           // the game's aspiration flags
    std::array<float, 5> traits{5, 5, 5, 5, 5}; // 0..10: nice, active, playful, outgoing, neat
    float mood = 0;                    // -100..100
    float aspiration_score = 0;        // -100..100
    bool female = false;
    // The Sims this one knows or could meet, with the daily relationship (-100..100).
    struct Known {
        uint32_t sim = 0;
        int relationship = 0;
        uint32_t flags = 0;  // the relationship's bits (Relationship::flags: 0x10 friends, 0x2 love, ...)
        int family = 0;      // how they're related (Relationship::family; 0 not family, 9 spouse)
        uint32_t age = 0;    // the other Sim's want_age bit, 0 if not known
        bool met = true;     // false: a Sim it could meet
    };
    std::vector<Known> known;
    // Skills by person data index, 0..10.
    std::map<int, float> skills;
    // The game's own check of a want (its checkTree), about another Sim or 0:
    // nothing when it can't be told, and fits() has the word.
    std::function<std::optional<bool>(const WantDefinition& want, uint32_t sim)> check;
};

// One Sim's wants and fears: the panel's slots, what its trees have opened
// up, and its aspiration meter.
class SimWants {
public:
    static constexpr size_t kWants = 4, kFears = 3, kLocks = 1;

    struct Slot {
        int node = -1;             // in WantLibrary::nodes(), -1 empty
        uint32_t want = 0;
        uint32_t sim = 0;          // the Sim it's about (a $Neighbor)
        uint32_t object = 0;       // the category, object or skill it's about
        int32_t number = 0;        // its number (money, level)
        int points = 0;            // what it's worth (negative for a fear)
        bool locked = false;
        double expires = std::numeric_limits<double>::infinity(); // game hours
        int64_t progress = 0;      // money earned towards it, so far
        uint32_t serial = 0;       // changes whenever the slot's content does
        bool fulfilled = false;    // emptied because it came true (until refilled)
        bool empty() const { return node < 0; }
    };
    std::array<Slot, kWants> wants;
    std::array<Slot, kFears> fears;

    // A want or fear come true.
    struct Outcome {
        bool fear = false;
        size_t slot = 0;
        int points = 0;
        uint32_t want = 0;
    };

    // Sets up a Sim seen for the first time: its life so far (born, the life
    // stages it has reached, single or married, children), then rolls.
    struct History {
        bool married = false;
        bool has_children = false;
        bool only_child = true;
        bool had_job = false;
        bool best_friend = false;
        bool friend_ = false;
        bool maxed_skill = false;
        std::vector<std::pair<uint32_t, uint32_t>> children; // (Sim GUID, want_age bit)
        int64_t funds = 0;
    };
    void begin(const WantLibrary& lib, const WantProfile& who, const History& history, double now);

    // Something happened: the slots it fulfils come true (points, emptied and
    // rolled again), and the trees move on. Returns what came true.
    std::vector<Outcome> handle(const WantLibrary& lib, const WantProfile& who, const WantEvent& event, double now);

    // Rolls every unlocked slot afresh (waking up, coming home); `chance`
    // rolls each only so often (1 for all of them).
    void reroll(const WantLibrary& lib, const WantProfile& who, double now, float chance = 1.0f);
    // Empties slots whose time is up, closes branches of the trees past their
    // time and fills empty slots.
    void refresh(const WantLibrary& lib, const WantProfile& who, double now);

    // Right-click: holds a slot (or lets it go). False when every lock is in use.
    bool toggle_lock(bool fear, size_t slot);
    size_t locks_used() const;

    // The aspiration meter: points into the life stage's levels.
    double meter = -1; // -1: not set yet
    // The meter as the person data keeps it (-1000..1000, six equal steps).
    static int to_person_data(const std::array<int, 7>& levels, double meter);
    static double from_person_data(const std::array<int, 7>& levels, int value);

    // The nodes open now, with when they close and whom they inherited.
    struct Open {
        double closes = std::numeric_limits<double>::infinity();
        uint32_t sim = 0;
    };
    const std::unordered_map<int, Open>& open() const { return m_open; }

    std::mt19937& rng() { return m_rng; }
    // A node's advertised score for this Sim and the Sim it's about (0 rules it out).
    static float advertised(const WantNode& node, const WantProfile& who, std::optional<int> relationship);
    // Whether a want about another Sim can be about this one: no romance
    // with family or across ages, meeting only strangers, family wants only
    // with family, no befriending a friend already.
    static bool fits(const WantDefinition& want, const WantProfile& who, const WantProfile::Known& other);

private:
    void fire(const WantLibrary& lib, const WantEvent& event, double now);
    bool matches(const WantLibrary& lib, const WantNode& node, const WantEvent& event) const;
    bool slot_matches(const WantLibrary& lib, const Slot& slot, const WantEvent& event) const;
    void fill(const WantLibrary& lib, const WantProfile& who, Slot& slot, bool fear, double now);
    bool shown(uint32_t want, uint32_t object, uint32_t sim) const;
    static bool allowed(const WantDefinition& want, const WantProfile& who, uint32_t sim);
    std::unordered_map<int, Open> m_open;
    uint32_t m_serial = 0;
    std::mt19937 m_rng{std::random_device{}()};
};

} // namespace genie
