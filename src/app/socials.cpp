// Socials: clicking another Sim with one picked opens a pie menu of the
// game's social interactions ("Talk.../Chat", "Hug.../Friendly", ...). The
// picked Sim walks up to the other, both turn to face each other, the other
// accepts or rejects (by how it feels about the asker and its mood), and
// both play the game's paired animations for it. Relationships, the social
// need and the Wants and Fears it touches change with the outcome.
//
// The game runs these through each social's own scripts; here they are
// worked out from a table of the base game's socials instead, with the
// game's own menu names, animations and want GUIDs.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <utility>

namespace genie {
namespace {

struct Social {
    const char* name; // as the person's interaction table names it
    // The asker's and the other's animations, accepted and rejected (an
    // empty rejection plays the acceptance). "a2a-..." pairs are made
    // together: both are placed from the asker's spot.
    const char* asker_accept;
    const char* asker_reject;
    const char* other_accept;
    const char* other_reject;
    int shown_at;  // the asker's daily relationship it's offered from
    int accept_at; // where it's even odds the other says yes
    int change;    // to the daily relationship when accepted (mean ones are negative)
    enum Kind : uint8_t { Friendly, Romantic, Mean, Family } kind;
    bool grown_ups = false; // teens and up only
    // Wants it fulfils: the asker's and the other's when accepted, the
    // asker's fear when rejected (0 for none).
    uint32_t asker_want = 0, asker_want2 = 0, other_want = 0, other_want2 = 0, rejected = 0, rejected2 = 0;
};

namespace wid {
constexpr uint32_t Meet = 0x0d9acdbc, TalkTo = 0xad9acdee, BeTalkedTo = 0x0db3b540, BadConversation = 0x2deedf24,
                   Joke = 0xcdc93818, Entertain = 0x6dc937dd, RejectedEntertain = 0x0deedfd8, BadJoke = 0x6dcd3e60,
                   Appreciate = 0xedc933ee, BeAppreciated = 0x4dd13d7d, RejectedAppreciate = 0xcdeedf95,
                   GiveBackrub = 0x6dc9344f, GetBackrub = 0x2dc9346e, RejectedBackrub = 0x6deee018,
                   Apologize = 0xadc93415, BeApologizedTo = 0xedc9342f, Hug = 0xadb3a58d, BeHugged = 0xadb3b256,
                   RejectedHug = 0xedeedec4, Tickle = 0x4db3b5a9, BeTickled = 0xedb3b350, RejectedTickle = 0x8deedf52,
                   PlayWith = 0x6db3a618, BePlayedWith = 0x8db3b44a, RejectedPlay = 0x2deedf3c, Irritate = 0x6dc93896,
                   BeIrritated = 0xadc938b8, BePoked = 0xcdc93861, BeShoved = 0x0dc93844, BeSlapped = 0xadc9382c,
                   FightRelative = 0x4dd67261, FlirtWith = 0x2d9acdef, BeFlirtedWith = 0x6dc93879, RejectedFlirt = 0x8deee004,
                   Kiss = 0xed9acdc5, FirstKiss = 0x2da69c2e, RejectedKiss = 0xedaa93a6, RejectedFirstKiss = 0xedaa934d,
                   MakeOut = 0x8d9acdce, RejectedMakeOut = 0x6daa93f3, BeFriends = 0xcddf33d0, BestFriends = 0xada681f9,
                   MakeEnemy = 0xedd67228, FallInLove = 0xcdaa9450;
} // namespace wid

constexpr const char* kListenYes = "a-soc-talkListen-side-loop150-agree-med";
constexpr const char* kListenNo = "a-soc-talkListen-side-loop100-disagree-med";

// clang-format off
const Social kSocials[] = {
    {"Talk.../Chat", "a-soc-talkTalk-loop1xTalkMe", "", kListenYes, kListenNo, -100, -40, 4, Social::Friendly, false,
        wid::TalkTo, 0, wid::BeTalkedTo, 0, wid::BadConversation},
    {"Talk.../Brag", "a-soc-talkTalk-loop1xTalkHiInARow", "", "a-soc-talkListen-side-loop150-agree-wow", kListenNo, -100, -10, 2,
        Social::Friendly, false, wid::TalkTo, 0, wid::BeTalkedTo, 0, wid::BadConversation},
    {"Talk.../Gossip", "a2a-soc-gossip-gossiper-accept", "a2a-soc-gossip-gossiper-reject", "a2a-soc-gossip-gossipee-accept",
        "a2a-soc-gossip-gossipee-reject", 5, 20, 5, Social::Friendly, false, wid::TalkTo, 0, wid::BeTalkedTo, 0, wid::BadConversation},
    {"Talk.../Tell Secret", "a2a-soc-gossip-gossiper-accept", "a2a-soc-gossip-gossiper-reject", "a2a-soc-gossip-gossipee-accept",
        "a2a-soc-gossip-gossipee-reject", 35, 50, 7, Social::Friendly, false, wid::TalkTo, 0, wid::BeTalkedTo, 0, wid::BadConversation},
    {"Entertain.../Joke", "a-soc-talkTalk-loop1xPunchline", "", "a-soc-talkRespond-side-loop100-agree-laugh",
        "a-soc-talkRespond-side-loop100-disagree-disgust", -30, -10, 5, Social::Friendly, false,
        wid::Joke, wid::Entertain, 0, 0, wid::RejectedEntertain, wid::BadJoke},
    {"Appreciate.../Admire", "a2a-soc-admire-admirer-accept", "a2a-soc-admire-admirer-reject", "a2a-soc-admire-admiree-accept",
        "a2a-soc-admire-admiree-reject", -10, 5, 5, Social::Friendly, false, wid::Appreciate, 0, wid::BeAppreciated, 0, wid::RejectedAppreciate},
    {"Appreciate.../Cheer Up", "a2a-soc-cheerUp-cheerer-accept", "a2a-soc-cheerUp-cheerer-reject", "a2a-soc-cheerUp-cheeree-accept",
        "a2a-soc-cheerUp-cheeree-reject", 0, 15, 5, Social::Friendly, false, wid::Appreciate, 0, wid::BeAppreciated, 0, wid::RejectedAppreciate},
    {"Appreciate.../Apologize", "a2a-soc-apologize-apologizer-standing", "", "a2a-soc-apologize-apologizee-standing", "", -100, -20, 6,
        Social::Friendly, false, wid::Apologize, 0, wid::BeApologizedTo, 0, 0},
    {"Appreciate.../Backrub", "a2a-soc-backrub-backrubber-accept", "a2a-soc-backrub-backrubber-reject",
        "a2a-soc-backrub-backrubbee-accept", "a2a-soc-backrub-backrubbee-reject", 25, 40, 7, Social::Friendly, true,
        wid::GiveBackrub, 0, wid::GetBackrub, 0, wid::RejectedBackrub},
    {"Hug.../Friendly", "a2a-soc-hugFriendly-hugger-accept", "a2a-soc-hugFriendly-hugger-reject", "a2a-soc-hugFriendly-huggee-accept",
        "a2a-soc-hugFriendly-huggee-reject", 15, 30, 6, Social::Friendly, false, wid::Hug, 0, wid::BeHugged, 0, wid::RejectedHug},
    {"Hug.../Squeeze", "a2a-soc-hugSqueeze-hugger-accept", "a2a-soc-hugSqueeze-hugger-reject", "a2a-soc-hugSqueeze-huggee-accept",
        "a2a-soc-hugSqueeze-huggee-reject", 35, 50, 8, Social::Friendly, false, wid::Hug, 0, wid::BeHugged, 0, wid::RejectedHug},
    {"Play.../Tickle", "a2a-soc-play-tickle-tickler-accept", "a2a-soc-play-tickle-tickler-reject", "a2a-soc-play-tickle-ticklee-accept",
        "a2a-soc-play-tickle-ticklee-reject", 10, 25, 6, Social::Friendly, false,
        wid::Tickle, wid::PlayWith, wid::BeTickled, wid::BePlayedWith, wid::RejectedTickle, wid::RejectedPlay},
    {"Play.../Punch U - Punch Me", "a2a-soc-playPunchU-player-accept", "a2a-soc-playPunchU-player-reject",
        "a2a-soc-playPunchU-playee-accept", "a2a-soc-playPunchU-playee-reject", 10, 25, 5, Social::Friendly, false,
        wid::PlayWith, 0, wid::BePlayedWith, 0, wid::RejectedPlay},
    {"Irritate.../Annoy", "a2a-soc-annoy-annoyer", "", "a2a-soc-annoy-annoyee", "", -100, 0, -6, Social::Mean, false,
        wid::Irritate, 0, wid::BeIrritated, 0, 0},
    {"Irritate.../Insult", "a2a-soc-irritate-insult-insulter", "", "a2a-soc-irritate-insult-insultee", "", -100, 0, -8, Social::Mean,
        false, wid::Irritate, 0, wid::BeIrritated, 0, 0},
    {"Fight.../Poke", "a2a-soc-fightPoke-fighter", "", "a2a-soc-fightPoke-fightee", "", -100, 0, -6, Social::Mean, false,
        wid::Irritate, 0, wid::BePoked, 0, 0},
    {"Fight.../Shove", "a2a-soc-fightShove-shover", "", "a2a-soc-fightShove-shovee", "", -100, 0, -10, Social::Mean, false,
        wid::Irritate, 0, wid::BeShoved, 0, 0},
    {"Fight.../Slap", "a2a-soc-fight-slap-slapper", "", "a2a-soc-fight-slap-slappee", "", -100, 0, -12, Social::Mean, false,
        wid::Irritate, 0, wid::BeSlapped, 0, 0},
    {"Flirt.../Charm", "a2a-soc-flirtCharm-flirter-accept", "a2a-soc-flirtCharm-flirter-reject", "a2a-soc-flirtCharm-flirtee-accept",
        "a2a-soc-flirtCharm-flirtee-reject", 0, 15, 5, Social::Romantic, true, wid::FlirtWith, 0, wid::BeFlirtedWith, 0, wid::RejectedFlirt},
    {"Flirt.../Hit On", "a2a-soc-flirtHitOn-flirter-accept", "a2a-soc-flirtHitOn-flirter-reject", "a2a-soc-flirtHitOn-flirtee-accept",
        "a2a-soc-flirtHitOn-flirtee-reject", 15, 30, 6, Social::Romantic, true, wid::FlirtWith, 0, wid::BeFlirtedWith, 0, wid::RejectedFlirt},
    {"Flirt.../Hold Hands", "a2a-soc-flirtHoldHands-flirter-accept", "a2a-soc-flirtHoldHands-flirter-reject",
        "a2a-soc-flirtHoldHands-flirtee-accept", "a2a-soc-flirtHoldHands-flirtee-reject", 30, 45, 7, Social::Romantic, true,
        wid::FlirtWith, 0, wid::BeFlirtedWith, 0, wid::RejectedFlirt},
    {"Hug.../Romantic", "a2a-soc-hugRomantic-hugger-accept", "a2a-soc-hugRomantic-hugger-reject", "a2a-soc-hugRomantic-huggee-accept",
        "a2a-soc-hugRomantic-huggee-reject", 40, 55, 8, Social::Romantic, true, wid::Hug, 0, wid::BeHugged, 0, wid::RejectedHug},
    {"Kiss.../Peck", "a2a-soc-kissPeck-kisser-accept", "a2a-soc-kissPeck-kisser-reject", "a2a-soc-kissPeck-kissee-accept",
        "a2a-soc-kissPeck-kissee-reject", 25, 40, 7, Social::Romantic, true, wid::Kiss, 0, 0, 0, wid::RejectedKiss},
    {"Kiss.../Tender", "a2a-soc-kissTenderKiss-kisser-accept", "a2a-soc-kissTenderKiss-kisser-reject",
        "a2a-soc-kissTenderKiss-kissee-accept", "a2a-soc-kissTenderKiss-kissee-reject", 35, 50, 8, Social::Romantic, true,
        wid::Kiss, 0, 0, 0, wid::RejectedKiss},
    {"Kiss.../Romantic", "a2a-soc-kissRomantic-kisser-accept", "a2a-soc-kissRomantic-kisser-reject",
        "a2a-soc-kissRomantic-kissee-accept", "a2a-soc-kissRomantic-kissee-reject", 45, 60, 9, Social::Romantic, true,
        wid::Kiss, 0, 0, 0, wid::RejectedKiss},
    {"Kiss.../Make Out", "a2a-soc-kissMakeOut-kisser-start", "a2a-soc-kissMakeOut-kisser-reject", "a2a-soc-kissMakeOut-kissee-start",
        "a2a-soc-kissMakeOut-kissee-reject", 55, 70, 10, Social::Romantic, true, wid::MakeOut, wid::Kiss, 0, 0, wid::RejectedMakeOut},
    {"Kiss.../Family Kiss", "a2a-soc-kissFamily-kisser-accept", "", "a2a-soc-kissFamily-kissee-accept", "", -100, -50, 5,
        Social::Family, false},
};
// clang-format on

// How the longer socials go on once accepted: the asker's and the other's
// animations, a pair at a time, as the game's own objects for them play them.
using AnimationPair = std::pair<std::string, std::string>;
std::vector<AnimationPair> goes_on(std::string_view social, std::mt19937& rng)
{
    const auto between = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    std::vector<AnimationPair> out;
    // One of the numbered loops after another, then its end.
    const auto loops = [&](const std::string& asker, const std::string& other, int count) {
        constexpr int kLoops = 3;
        for (int i = 0; i < count; ++i) {
            const std::string loop = "-loop" + std::to_string(between(1, kLoops));
            out.emplace_back(asker + loop, other + loop);
        }
        out.emplace_back(asker + "-stop", other + "-stop");
    };
    if (social == "Appreciate.../Backrub") {
        loops("a2a-soc-backrub-backrubber", "a2a-soc-backrub-backrubbee", between(4, 6));
    } else if (social == "Kiss.../Make Out") {
        loops("a2a-soc-kissMakeOut-kisser", "a2a-soc-kissMakeOut-kissee", between(2, 3));
    } else if (social == "Play.../Punch U - Punch Me") {
        // The one asked punches first; then they swap over, and each ends as
        // the other began. (The last loop of a turn is a breather, a sore arm
        // only for the one that took a hard punch.)
        const std::string punch = "a2a-soc-playPunchU-";
        const std::string hit = punch + "player", hitter = punch + "playee";
        const auto turn = [&](bool asker_hit) {
            const auto add = [&](const char* taking, const char* giving) {
                const std::string a = hit + taking, b = hitter + giving;
                out.emplace_back(asker_hit ? a : b, asker_hit ? b : a);
            };
            for (int i = between(3, 5); i > 0; --i) {
                if (between(0, 2)) {
                    add("-loopSoft", "-loopSoft");
                } else {
                    add("-loopHard", "-loopHard");
                    add("-loopHurt", "-loopBreath");
                }
            }
            add("-loopBreath", "-loopBreath");
        };
        turn(true);
        out.emplace_back(punch + "transPunching", punch + "transReceiving");
        turn(false);
        out.emplace_back(hit + "-stop", hitter + "-stop");
    }
    return out;
}

// The game's relationship bits (see Relationship::flags).
constexpr uint32_t kCrush = 0x1, kLove = 0x2, kMarried = 0x8, kFriends = 0x10, kBestFriends = 0x20, kEnemies = 0x80,
                   kKnown = 0x8000;
constexpr size_t kSocialMotive = 14, kFunMotive = 15, kMoodMotive = 3;

const Social* social_named(const std::string& name)
{
    for (const Social& s : kSocials)
        if (name == s.name) return &s;
    return nullptr;
}

bool grown_up(char age) { return age == 't' || age == 'a' || age == 'e'; }

// Whether two of these ages can be asked to at all.
bool social_between(const Social& s, char mine, char theirs)
{
    const auto young = [](char age) { return age == 'b' || age == 'p'; };
    if (young(mine) || young(theirs)) return false;
    if ((s.grown_ups || s.kind == Social::Romantic) && (!grown_up(mine) || !grown_up(theirs))) return false;
    // Romance: teens with teens, adults and elders with each other.
    return s.kind != Social::Romantic || (mine == 't') == (theirs == 't');
}

gfx::Mat4 root_matrix(const RootPlacement& r) { return gfx::Mat4::translation(r.x, r.y, 0) * gfx::Mat4::rotation_z(r.yaw); }

// What a social is, for two adults, up to the answer: some begin before the
// other makes up their mind ("...-start", one leaning in).
std::vector<AnimationPair> social_parts(const Social& s, bool accepted, char mine, char theirs, const std::function<bool(const std::string&)>& exists)
{
    AnimationPair answer{accepted || !*s.asker_reject ? s.asker_accept : s.asker_reject, accepted || !*s.other_reject ? s.other_accept : s.other_reject};
    // Children and teens among themselves stick out their tongues instead.
    if (std::string_view(s.name) == "Irritate.../Annoy" && mine == theirs && (mine == 'c' || mine == 't')) {
        answer = {"a2a-soc-annoy-nyahNyah-annoyer", "a2a-soc-annoy-nyahNyah-annoyee"};
    }
    std::vector<AnimationPair> parts;
    const auto start_of = [](std::string n) {
        for (const std::string_view end : {"-accept", "-reject"}) {
            if (n.ends_with(end)) return n.substr(0, n.size() - end.size()) + "-start";
        }
        return std::string{};
    };
    // (Making out has one too, but as its first part: turned down, it's
    // from where the two stand.)
    const bool begins = std::string_view(s.asker_accept).ends_with("-accept");
    const AnimationPair start{start_of(answer.first), start_of(answer.second)};
    if (begins && !start.first.empty() && !start.second.empty() && exists(start.first) && exists(start.second)) parts.push_back(start);
    parts.push_back(std::move(answer));
    return parts;
}

// The asker's and the other's halves of an animation as Sims of these ages
// do it. The table names what two adults do; the game has others for many
// pairs ("a2c-soc-hugFriendly-hugger-accept" with "c2a-...-huggee-accept"),
// where one kneels or bends down to the other, and two made for different
// pairs don't meet. Teens and elders without their own do as adults do.
AnimationPair for_ages(const AnimationPair& adults, char mine, char theirs, const std::function<bool(const std::string&)>& exists)
{
    const auto grown = [](char age) { return age == 't' || age == 'e' ? 'a' : age; };
    const auto& [asker, other] = adults;
    if (asker.starts_with("a2a-") && other.starts_with("a2a-")) {
        const auto pair = [](char a, char b, const std::string& n) { return std::string{a, '2', b} + n.substr(3); };
        for (const auto& [a, b] : {std::pair{mine, theirs}, std::pair{grown(mine), grown(theirs)}}) {
            AnimationPair own{pair(a, b, asker), pair(b, a, other)};
            if (exists(own.first) && exists(own.second)) return own;
        }
    }
    // Each on its own: a child's among children, where it has one.
    const auto alone = [&](const std::string& n, char age) {
        if (age != 'c') return n;
        const std::string own = n.starts_with("a2a-") ? "c2c-" + n.substr(4) : n.starts_with("a-") ? "c-" + n.substr(2) : std::string{};
        return !own.empty() && exists(own) ? own : n;
    };
    return {alone(asker, mine), alone(other, theirs)};
}

std::mt19937& social_rng()
{
    static std::mt19937 rng{std::random_device{}()};
    return rng;
}

} // namespace

std::optional<bool> NeighborhoodView::social_check(const std::string& name, const Walker& w, const Walker& other)
{
    // The check of the person's own pie menu ("Social - Hug - Friendly -
    // TEST"): how they feel about each other, their ages, family.
    constexpr uint32_t kPersonGroup = 0x7F01EC29;
    constexpr uint16_t kPersonTable = 0x81;
    auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    auto them = m_vm_objects.find(static_cast<int16_t>(other.object_id));
    if (me == m_vm_objects.end() || them == m_vm_objects.end()) return std::nullopt;
    const auto entries = m_interactions.entries(kPersonGroup, 0, kPersonTable, walker_age(w));
    if (entries.empty()) return std::nullopt;
    for (const MenuEntry& e : entries) {
        if (e.name != name) continue;
        if (!e.guard) return true;
        VmObject asking = me->second, owner = them->second; // checks don't keep what they change
        owner.private_group = kPersonGroup;
        const auto r = m_vm.run(e.guard, asking, owner, them->first);
        m_vm.action_strings.clear();
        if (r == SimAntics::Result::Unknown) {
            log::debug("{}: its check can't be worked out ({})", name, m_vm.unknown_reason());
            return std::nullopt;
        }
        return r == SimAntics::Result::True;
    }
    return false; // not for a Sim of this age
}

NeighborhoodView::Walker* NeighborhoodView::walker_by_id(uint16_t id)
{
    for (Walker& w : m_walkers)
        if (w.object_id == id) return &w;
    return nullptr;
}

char NeighborhoodView::walker_age(const Walker& w) const
{
    auto sim = m_animated_sims.find(w.model);
    return sim == m_animated_sims.end() ? 'a' : sim->second.rig.age;
}

uint32_t NeighborhoodView::walker_guid(const Walker& w) const
{
    auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    return o == m_vm_objects.end() ? 0 : o->second.guid;
}

Relationship* NeighborhoodView::relationship(uint32_t from, uint32_t to, bool create)
{
    auto a = m_neighbor_ids.find(from), b = m_neighbor_ids.find(to);
    if (a == m_neighbor_ids.end() || b == m_neighbor_ids.end()) return nullptr;
    auto& list = m_relationships[a->second];
    for (auto& [id, r] : list)
        if (id == b->second) return &r;
    if (!create) return nullptr;
    list.emplace_back(b->second, Relationship{});
    return &list.back().second;
}

void NeighborhoodView::adjust_motive(Walker& w, size_t motive, float change)
{
    // The Sim's needs live in its script state once its scripts have run;
    // until then only on the Sim itself: keep both the same.
    auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    if (o != m_vm_objects.end() && !o->second.motives_known && w.motives_known) {
        o->second.motives = w.motives;
        o->second.motives_known = true;
    }
    if (o != m_vm_objects.end() && o->second.motives_known) {
        float& m = o->second.motives[motive];
        m = std::clamp(m + change, -100.0f, 100.0f);
        w.motives = o->second.motives;
        w.motives_known = true;
    } else if (w.motives_known) {
        float& m = w.motives[motive];
        m = std::clamp(m + change, -100.0f, 100.0f);
    } else {
        return;
    }
    log::info("Sim {}: need {} {:+.0f} (now {:.0f})", w.object_id, motive, change, w.motives[motive]);
}

bool NeighborhoodView::open_social_menu(int other, float nx, float ny)
{
    if (m_selected_sim < 0 || other < 0 || other == m_selected_sim) return false;
    const Walker& me = m_walkers[static_cast<size_t>(m_selected_sim)];
    const Walker& them = m_walkers[static_cast<size_t>(other)];
    const char my_age = walker_age(me), their_age = walker_age(them);
    // Babies and toddlers have socials of their own (cuddle, play with) not done yet.
    if (my_age == 'b' || my_age == 'p' || their_age == 'b' || their_age == 'p') {
        log::info("Socials with babies and toddlers aren't available yet");
        return false;
    }
    const uint32_t my_guid = walker_guid(me), their_guid = walker_guid(them);
    const Relationship* rel = relationship(my_guid, their_guid, false);
    const int daily = rel ? rel->daily : 0;
    const bool family = rel && rel->family != 0 && rel->family != 9;
    set_script_globals();
    PieMenu pie{nx, ny, {}, {}, {}, {}, 0};
    pie.sim = them.object_id;
    for (const Social& s : kSocials) {
        if (!social_between(s, my_age, their_age)) continue;
        // As the game's own check has it, else by how well they get on.
        if (const auto check = social_check(s.name, me, them)) {
            if (!*check) continue;
        } else {
            if (s.kind == Social::Romantic && family) continue;
            if (s.kind == Social::Family && !family) continue;
            if (daily < s.shown_at) continue;
        }
        pie.items.push_back(s.name);
        pie.rejected.push_back(false);
        pie.actions.push_back(0);
        pie.args.emplace_back();
    }
    log::info("Socials with Sim {}: {} offered (daily relationship {})", them.object_id, pie.items.size(), daily);
    if (pie.items.empty()) return false;
    m_pie = std::move(pie);
    return true;
}

void NeighborhoodView::sweep_list_socials()
{
    // Every social with each of the others at home, however they feel about
    // each other: said yes to, and no where it can be.
    Sweep& s = *m_sweep;
    const Walker& me = m_walkers[static_cast<size_t>(s.sim)];
    std::vector<SweepItem> all;
    for (const Walker& w : m_walkers) {
        if (!w.household || &w == &me) continue;
        for (const Social& social : kSocials) {
            const std::string name = social.name;
            if (!social_between(social, walker_age(me), walker_age(w))) continue;
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(s.only) == std::string::npos) continue;
            for (const bool accepted : {true, false}) {
                if (!accepted && !*social.asker_reject) continue;
                SweepItem item;
                item.object = std::format("{} with {}", walker_age(me), walker_age(w));
                item.interaction = name;
                item.with = w.object_id;
                item.accepted = accepted;
                all.push_back(std::move(item));
            }
        }
    }
    for (size_t i = 0; i < all.size(); ++i) {
        if (static_cast<int>(i % static_cast<size_t>(s.parts)) == s.part - 1) s.items.push_back(std::move(all[i]));
    }
    log::info("Sweep: {} socials", s.items.size());
}

void NeighborhoodView::approach_sim(Walker& w, uint16_t other_id, const std::string& name)
{
    Walker* other = walker_by_id(other_id);
    if (!other || other == &w || !social_named(name)) return;
    const Social& s = *social_named(name);
    // How far apart the two stand: as the paired animations have them, else
    // a little over arm's length.
    float apart = 1.0f;
    auto rig = m_animated_sims.find(w.model);
    auto other_rig = m_animated_sims.find(other->model);
    if (rig != m_animated_sims.end() && other_rig != m_animated_sims.end()) {
        const auto exists = [&](const std::string& n) { return has_animation(n + "_anim"); };
        const AnimationPair first = for_ages(social_parts(s, true, walker_age(w), walker_age(*other), exists).front(), walker_age(w), walker_age(*other), exists);
        auto mine = animation(first.first + "_anim");
        auto theirs = animation(first.second + "_anim");
        if (mine && theirs && first.first.size() > 3 && first.first[1] == '2') {
            const RootPlacement a = root_placement(rig->second.rig.skeleton, *mine, 0);
            const RootPlacement b = root_placement(other_rig->second.rig.skeleton, *theirs, 0);
            const float d = std::hypot(a.x - b.x, a.y - b.y);
            if (a.found && b.found && d > 0.3f && d < 2.5f) apart = d;
        }
    }
    // A spot that far from the other Sim, on the asker's side if it can be
    // reached, else round about.
    const float base = std::atan2(w.y - other->y, w.x - other->x);
    bool going = false;
    for (int k = 0; k < 8 && !going; ++k) {
        const float turn = (k + 1) / 2 * 0.785398f * (k % 2 ? 1.0f : -1.0f);
        const float angle = base + turn;
        const float x = other->x + apart * std::cos(angle), y = other->y + apart * std::sin(angle);
        if (x < 0 || y < 0 || x >= static_cast<float>(m_walk_map.width()) || y >= static_cast<float>(m_walk_map.height())) continue;
        if (!m_walk_map.walkable(other->level, static_cast<int>(x), static_cast<int>(y))) continue;
        if (std::hypot(x - w.x, y - w.y) < 0.2f && w.level == other->level) {
            w.path.clear();
            w.next = 0;
            going = true;
            break;
        }
        walk_to(w, other->level, x, y);
        going = !w.path.empty();
    }
    if (!going) {
        log::info("{}: no way to reach Sim {}", name, other_id);
        return;
    }
    w.action = name;
    w.pending_object = static_cast<size_t>(-1);
    w.social_with = other_id;
    w.face = true;
    // (Faced properly once there: start_social turns both.)
    const float to_x = other->x - w.x, to_y = other->y - w.y;
    w.face_yaw = std::atan2(-to_x, to_y);
}

void NeighborhoodView::start_social(Walker& w)
{
    const uint16_t other_id = w.social_with;
    const std::string name = w.action;
    w.social_with = 0;
    w.action.clear();
    Walker* other = walker_by_id(other_id);
    const Social* s = social_named(name);
    if (!other || !s) return;
    if (std::hypot(other->x - w.x, other->y - w.y) > 3.0f || other->level != w.level) {
        log::info("{}: Sim {} moved away", name, other_id);
        return;
    }
    const uint32_t my_guid = walker_guid(w), their_guid = walker_guid(*other);

    // Do they know each other? The first social is meeting.
    Relationship* mine = relationship(my_guid, their_guid, true);
    Relationship* theirs = relationship(their_guid, my_guid, true);
    const bool met = (mine && (mine->flags & kKnown)) || (theirs && (theirs->flags & kKnown));
    const int their_daily = theirs ? theirs->daily : 0;

    // Yes or no: how the other feels about the asker, and its mood.
    bool accepted = true;
    if (s->kind != Social::Mean) {
        const float mood = other->motives_known ? other->motives[kMoodMotive] : 0;
        const float chance = std::clamp(0.55f + (their_daily - s->accept_at) / 50.0f + mood / 300.0f, 0.05f, 0.97f);
        accepted = std::uniform_real_distribution<float>(0, 1)(social_rng()) < chance;
        if (m_social_answer) accepted = *std::exchange(m_social_answer, std::nullopt);
        log::info("{} with Sim {}: {} (chance {:.0f}%)", name, other_id, accepted ? "accepted" : "rejected", chance * 100);
    } else {
        log::info("{} with Sim {}", name, other_id);
    }

    // Face each other (whatever turn their last animations ended with).
    w.pending_turn = 0;
    w.yaw = std::atan2(-(other->x - w.x), other->y - w.y);
    place_walker(w);
    const bool other_free = !other->activity && !other->walking() && !other->face && other->pending_tree == 0 && other->social_with == 0;
    if (other_free) {
        other->pending_turn = 0;
        other->yaw = std::atan2(-(w.x - other->x), w.y - other->y);
        place_walker(*other);
    }

    // What they play: how it begins, whether it's liked or not, and how the
    // longer ones go on.
    const auto exists = [&](const std::string& n) { return has_animation(n + "_anim"); };
    std::vector<AnimationPair> parts = social_parts(*s, accepted, walker_age(w), walker_age(*other), exists);
    if (accepted) {
        for (AnimationPair& more : goes_on(name, social_rng())) parts.push_back(std::move(more));
    }
    for (AnimationPair& part : parts) part = for_ages(part, walker_age(w), walker_age(*other), exists);
    const std::string my_anim = parts.front().first, their_anim = parts.front().second;

    auto activity_for = [&](const std::string& anim, uint16_t with) {
        Activity a;
        a.object = static_cast<size_t>(-1);
        a.instance = 0;
        a.name = name;
        a.with_sim = with;
        a.plan.steps.push_back({anim, "", 0});
        a.plan.complete = true;
        return a;
    };
    Activity mine_a = activity_for(my_anim, other_id);
    std::optional<Activity> theirs_a;
    if (other_free) theirs_a = activity_for(their_anim, w.object_id);
    for (size_t i = 1; i < parts.size(); ++i) {
        mine_a.plan.steps.push_back({parts[i].first, "", 0});
        if (theirs_a) theirs_a->plan.steps.push_back({parts[i].second, "", 0});
    }
    // A pair made together plays from one place: where the asker stands.
    auto rig = m_animated_sims.find(w.model);
    auto other_rig = m_animated_sims.find(other->model);
    auto my_animation = animation(my_anim + "_anim");
    auto their_animation = animation(their_anim + "_anim");
    if (theirs_a && my_anim.size() > 3 && my_anim[1] == '2' && rig != m_animated_sims.end() && other_rig != m_animated_sims.end() &&
        my_animation && their_animation) {
        const RootPlacement a = root_placement(rig->second.rig.skeleton, *my_animation, 0);
        const RootPlacement b = root_placement(other_rig->second.rig.skeleton, *their_animation, 0);
        if (a.found && b.found) {
            const gfx::Mat4 shared = m_instances[w.instance].world * root_matrix(a).inverse();
            // Only if that puts the other about where it stands.
            const gfx::Mat4 start = m_lot_world.inverse() * shared * root_matrix(b);
            const float off = std::hypot(start.m[12] - other->x, start.m[13] - other->y);
            if (off < 0.6f) {
                mine_a.shared_anchor = shared;
                theirs_a->shared_anchor = shared;
            } else {
                log::debug("{}: the pair's animations start {:.2f} from where the other stands; each played on its own", name, off);
            }
        }
    }
    sweep_activity_ended(w, mine_a, my_anim + ", " + their_anim, static_cast<int>(parts.size()), 0, {});
    w.activity = std::move(mine_a);
    if (theirs_a) other->activity = std::move(*theirs_a);

    // What it changes: the relationship both ways, the social need.
    auto clamp100 = [](int v) { return std::clamp(v, -100, 100); };
    std::vector<std::pair<uint32_t, WantEvent>> events;
    auto event = [&](uint32_t sim, uint32_t want, uint32_t about) {
        if (!want || !sim) return;
        WantEvent e;
        e.want = want;
        e.sim = about;
        events.emplace_back(sim, e);
    };
    if (!met) {
        event(my_guid, wid::Meet, their_guid);
        event(their_guid, wid::Meet, my_guid);
    }
    const uint32_t mine_before = mine ? mine->flags : 0, theirs_before = theirs ? theirs->flags : 0;
    auto change = [&](Relationship* r, int daily) {
        if (!r) return;
        r->flags |= kKnown;
        r->daily = clamp100(r->daily + daily);
        if (daily != 0) r->lifetime = clamp100(r->lifetime + (daily > 0 ? std::max(1, daily / 4) : std::min(-1, daily / 4)));
        if (r->daily >= 50) r->flags |= kFriends;
        else if (r->daily < 40) r->flags &= ~kFriends;
        if ((r->flags & kFriends) && r->lifetime >= 60 && r->daily >= 70) r->flags |= kBestFriends;
        if (r->daily <= -50) r->flags |= kEnemies;
        else if (r->daily > -40) r->flags &= ~kEnemies;
        if (s->kind == Social::Romantic && daily > 0) {
            if (r->daily >= 40) r->flags |= kCrush;
            if (r->daily >= 70 && r->lifetime >= 70) r->flags |= kLove;
        }
    };
    if (accepted) {
        change(mine, s->change > 0 ? s->change : s->change / 2);
        change(theirs, s->change);
        event(my_guid, s->asker_want, their_guid);
        event(my_guid, s->asker_want2, their_guid);
        event(their_guid, s->other_want, my_guid);
        event(their_guid, s->other_want2, my_guid);
        if (s->asker_want == wid::Kiss || s->asker_want2 == wid::Kiss) {
            // The first kiss between them (as far as this game knows).
            if (!(mine_before & (kLove | kMarried)) && !m_kissed.contains({my_guid, their_guid})) event(my_guid, wid::FirstKiss, their_guid);
            m_kissed.insert({my_guid, their_guid});
            m_kissed.insert({their_guid, my_guid});
        }
        if (s->kind == Social::Mean && mine && mine->family != 0) event(my_guid, wid::FightRelative, their_guid);
    } else {
        change(mine, -(std::abs(s->change) / 2 + 1));
        change(theirs, -1);
        event(my_guid, s->rejected, their_guid);
        event(my_guid, s->rejected2, their_guid);
        if (s->rejected == wid::RejectedKiss && !m_kissed.contains({my_guid, their_guid})) event(my_guid, wid::RejectedFirstKiss, their_guid);
    }
    // New friends, enemies, love.
    auto milestones = [&](uint32_t sim, uint32_t about, uint32_t before, const Relationship* r) {
        if (!r) return;
        const uint32_t gained = r->flags & ~before;
        if (gained & kFriends) event(sim, wid::BeFriends, about);
        if (gained & kBestFriends) event(sim, wid::BestFriends, about);
        if (gained & kEnemies) event(sim, wid::MakeEnemy, about);
        if (gained & kLove) event(sim, wid::FallInLove, about);
    };
    milestones(my_guid, their_guid, mine_before, mine);
    milestones(their_guid, my_guid, theirs_before, theirs);
    // A good social fills the Social need (and playing or joking the Fun
    // one); a rejection or a mean one takes a little off.
    const bool fun = std::string_view(s->name).starts_with("Play") || std::string_view(s->name).starts_with("Entertain");
    for (Walker* who : {&w, other}) {
        const bool asked = who == &w;
        float social = 0, fun_change = 0;
        if (s->kind == Social::Mean) social = asked ? 4.0f : -6.0f;
        else if (accepted) {
            social = 12.0f;
            fun_change = fun ? 8.0f : 0.0f;
        } else social = asked ? -4.0f : 2.0f;
        adjust_motive(*who, kSocialMotive, social);
        if (fun_change != 0) adjust_motive(*who, kFunMotive, fun_change);
    }
    if (mine && theirs)
        log::info("{}: relationship now {}/{} (Sim {} to {}), {}/{} back", name, mine->daily, mine->lifetime, w.object_id, other_id,
            theirs->daily, theirs->lifetime);
    for (const auto& [sim, e] : events) want_event(sim, e);
}

} // namespace genie
