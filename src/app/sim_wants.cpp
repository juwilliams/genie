// Wants and fears on the open lot: each household Sim's panel, rolled from
// the game's want trees, and what fulfils it (see content/wants.h).

#include "app/neighborhood_view.h"

#include "content/buy_catalog.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace genie {
namespace {

// Person data the wants read and write.
constexpr size_t kAspiration = 46;          // the aspiration's flags
constexpr size_t kAspirationScore = 160;    // the meter, -1000..1000 in six steps
constexpr size_t kRewardsSpent = 161;       // aspiration reward points, in tens
constexpr size_t kRewardsEarned = 162;
constexpr size_t kFirstSkill = 9, kSkills = 10; // 9 cleaning .. 18 logic, 0..1000
constexpr size_t kGender = 65;              // 1 female
constexpr size_t kCareerLow = 89, kCareerHigh = 90;
// Personality, 0..1000: nice, active, playful, outgoing, neat.
constexpr size_t kTraits[5] = {2, 3, 5, 6, 7};
// The needs whose filling up is a trigger in the trees, by motive number.
constexpr std::pair<size_t, uint32_t> kNeedTriggers[] = {{7, want_ids::SatisfyHunger}, {6, want_ids::SatisfyComfort},
    {8, want_ids::SatisfyHygiene}, {9, want_ids::SatisfyBladder}, {5, want_ids::SatisfyEnergy}, {15, want_ids::SatisfyFun},
    {14, want_ids::SatisfySocial}};
constexpr float kNeedMet = 70;
// The meter slips back towards neutral while nothing happens: this much of
// the top level a game hour.
constexpr double kMeterDecay = 0.005;

bool asleep(const std::string& action)
{
    std::string a = action;
    std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return a.find("sleep") != std::string::npos || a.find("nap") != std::string::npos;
}

int16_t at(const std::vector<int16_t>& v, size_t i) { return i < v.size() ? v[i] : 0; }

} // namespace

WantProfile NeighborhoodView::want_profile(const VmObject& sim, char age, float mood) const
{
    const auto& pd = sim.person_data;
    WantProfile who;
    who.age = want_age::from_letter(age);
    if (!who.age) who.age = want_age::Adult;
    who.aspiration = static_cast<uint32_t>(static_cast<uint16_t>(at(pd, kAspiration)));
    for (size_t i = 0; i < 5; ++i) who.traits[i] = at(pd, kTraits[i]) / 100.0f;
    who.mood = std::clamp(mood, -100.0f, 100.0f);
    who.aspiration_score = at(pd, kAspirationScore) / 10.0f;
    who.female = at(pd, kGender) == 1;
    for (size_t i = 0; i < kSkills; ++i) who.skills[static_cast<int>(kFirstSkill + i)] = at(pd, kFirstSkill + i) / 100.0f;
    // Whom it knows: its relationships, by the neighbours' GUIDs; and the
    // rest of the neighbourhood, whom it could meet. The ages of the Sims on
    // the lot are known from their bodies.
    std::unordered_map<uint32_t, uint32_t> ages;
    for (const Walker& w : m_walkers) {
        if (auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id)); o != m_vm_objects.end()) {
            if (auto a = m_animated_sims.find(w.model); a != m_animated_sims.end()) ages[o->second.guid] = want_age::from_letter(a->second.rig.age);
        }
    }
    // Those elsewhere, from the neighborhood's record of them.
    auto age_of = [&](uint32_t guid) {
        if (auto it = ages.find(guid); it != ages.end()) return it->second;
        constexpr int kAge = 58;
        const auto id = m_neighbor_ids.find(guid);
        const auto stage = id != m_neighbor_ids.end() && m_vm.neighbor_data ? m_vm.neighbor_data(static_cast<int16_t>(id->second), kAge, true) : std::nullopt;
        return stage ? want_age::from_stage(*stage) : 0u;
    };
    std::unordered_set<uint32_t> known;
    if (auto me = m_neighbor_ids.find(sim.guid); me != m_neighbor_ids.end()) {
        if (auto rels = m_relationships.find(me->second); rels != m_relationships.end()) {
            std::unordered_map<uint16_t, uint32_t> guids;
            for (const auto& [guid, id] : m_neighbor_ids) guids[id] = guid;
            for (const auto& [to, r] : rels->second) {
                auto g = guids.find(to);
                if (g == guids.end() || g->second == sim.guid || !m_hood_characters.contains(g->second)) continue;
                // (A relationship record without the "known" bit can be family
                // never met; family counts as known.)
                const bool met = (r.flags & 0x8000) || r.family != 0 || r.daily != 0 || r.lifetime != 0;
                who.known.push_back({g->second, r.daily, r.flags, r.family, age_of(g->second), met});
                known.insert(g->second);
            }
        }
    }
    for (const auto& [guid, file] : m_hood_characters) {
        if (guid == sim.guid || known.contains(guid) || !m_neighbor_ids.contains(guid)) continue;
        who.known.push_back({guid, 0, 0, 0, age_of(guid), false});
    }
    return who;
}

void NeighborhoodView::check_wants(WantProfile& who, const VmObject& sim)
{
    constexpr uint32_t kWantChecks = 0x7F739728; // where the wants' scripts are
    if (m_want_checks.empty()) {
        std::string error;
        for (const ResourceKey& key : m_resources.keys_of_type(type_ids::Behavior)) {
            if (key.group != kWantChecks) continue;
            const auto data = m_resources.read(key, error);
            if (const auto code = data ? Behavior::parse(*data, error) : std::nullopt) m_want_checks[code->name] = static_cast<uint16_t>(key.instance);
        }
        if (m_want_checks.empty()) log::warn("Wants: the game's checks weren't found");
    }
    set_script_globals(); // (the first are rolled as the lot opens, before any script has run)
    const auto me = m_neighbor_ids.find(sim.guid);
    if (me == m_neighbor_ids.end()) return;
    who.check = [this, &sim, id = static_cast<int16_t>(me->second)](const WantDefinition& want, uint32_t about) -> std::optional<bool> {
        const auto script = m_want_checks.find(want.check);
        if (script == m_want_checks.end()) return std::nullopt;
        // Its parameters: the Sim by its neighbor id, and as the fourth the
        // Sim it's about, 0 for no one.
        std::array<int16_t, 8> args{id};
        if (about) {
            const auto other = m_neighbor_ids.find(about);
            if (other == m_neighbor_ids.end()) return std::nullopt;
            args[3] = static_cast<int16_t>(other->second);
        }
        const auto r = m_vm.check(kWantChecks, script->second, sim, args);
        if (r == SimAntics::Result::Unknown) {
            log::debug("Wants: {} can't be checked: {}", want.check, m_vm.check_reason());
            return std::nullopt;
        }
        return r == SimAntics::Result::True;
    };
}

void NeighborhoodView::update_wants(double game_hours)
{
    if (m_selected < 0) return;
    if (!m_wants_tried) {
        m_wants_tried = true;
        std::string error;
        if (!m_want_library.load(m_resources, error)) log::warn("Wants and fears unavailable: {}", error);
        // The objects' scripts tell of what happened through Want Satisfy.
        m_vm.want_satisfy = [this](int16_t owner, uint32_t want, int16_t subject, int16_t value, uint8_t mode) {
            auto o = m_vm_objects.find(owner);
            if (o == m_vm_objects.end() || !o->second.person) return;
            WantEvent e;
            e.want = want;
            e.number = value;
            e.silent = mode != 0;
            if (auto s = m_vm_objects.find(subject); subject && s != m_vm_objects.end()) {
                if (s->second.person) e.sim = s->second.guid;
                else e.object = s->second.guid;
            }
            // A skill is named by its person data index.
            if (const WantDefinition* d = m_want_library.find(want); d && d->subject == WantDefinition::Subject::Skill) {
                e.object = static_cast<uint32_t>(value);
            }
            want_event(o->second.guid, e);
        };
    }
    if (!m_want_library.loaded()) return;
    m_want_hours += game_hours;
    const double now = m_want_hours;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;

    // Money: earned (not in Buy or Build mode, where it's selling), and
    // what the family has, for the trees' triggers.
    int64_t earned = 0;
    bool funds_changed = false;
    if (m_lot_funds && m_want_funds && *m_lot_funds != *m_want_funds) {
        funds_changed = true;
        if (*m_lot_funds > *m_want_funds && !buy_mode() && !build_mode()) earned = *m_lot_funds - *m_want_funds;
    }
    m_want_funds = m_lot_funds;

    for (const Walker& w : m_walkers) {
        if (!w.household) continue;
        auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (o == m_vm_objects.end() || !o->second.guid || o->second.person_data.size() <= kRewardsEarned) continue;
        VmObject& sim = o->second;
        char age = 'a';
        if (auto a = m_animated_sims.find(w.model); a != m_animated_sims.end()) age = a->second.rig.age;
        WantProfile who = want_profile(sim, age, w.motives_known ? w.motives[3] : 0.0f);
        check_wants(who, sim);
        const auto levels = m_want_library.levels(who.age);
        auto [it, fresh] = m_sim_wants.try_emplace(sim.guid);
        SimWants& wants = it->second;
        WantWatch& watch = m_want_watch[sim.guid];
        const bool sleeping = w.activity && asleep(w.activity->name);
        if (fresh) {
            // Its life so far, from its relationships and household.
            SimWants::History h;
            if (auto me = m_neighbor_ids.find(sim.guid); me != m_neighbor_ids.end()) {
                if (auto rels = m_relationships.find(me->second); rels != m_relationships.end()) {
                    for (const auto& [to, r] : rels->second) {
                        h.married |= (r.flags & 0x8) != 0;
                        h.best_friend |= (r.flags & 0x20) != 0;
                        h.friend_ |= (r.flags & 0x30) != 0;
                    }
                }
            }
            if (who.age >= want_age::Adult) {
                for (const Walker& other : m_walkers) {
                    if (!other.household || &other == &w) continue;
                    auto oo = m_vm_objects.find(static_cast<int16_t>(other.object_id));
                    auto oa = m_animated_sims.find(other.model);
                    if (oo == m_vm_objects.end() || oa == m_animated_sims.end()) continue;
                    const uint32_t a = want_age::from_letter(oa->second.rig.age);
                    if (a && a <= want_age::Teen) h.children.emplace_back(oo->second.guid, a);
                }
            }
            h.has_children = !h.children.empty();
            h.had_job = at(sim.person_data, kCareerLow) != 0 || at(sim.person_data, kCareerHigh) != 0;
            for (size_t i = 0; i < kSkills; ++i) h.maxed_skill |= at(sim.person_data, kFirstSkill + i) >= 1000;
            h.funds = m_lot_funds.value_or(0);
            wants.meter = SimWants::from_person_data(levels, at(sim.person_data, kAspirationScore));
            wants.begin(m_want_library, who, h, now);
            watch.lot = lot;
            for (size_t i = 0; i < kSkills; ++i) watch.skill_points[i] = at(sim.person_data, kFirstSkill + i) / 100;
            watch.motives = w.motives;
            watch.sleeping = sleeping;
            watch.rolled_day = m_clock.day();
            watch.six_hours = now;
            size_t shown = 0;
            for (const auto& s : wants.wants) shown += s.empty() ? 0 : 1;
            for (const auto& s : wants.fears) shown += s.empty() ? 0 : 1;
            log::info("Wants: {:08X} rolled {} wants and fears from {} open nodes", sim.guid, shown, wants.open().size());
            continue;
        }
        // Coming to a lot again: some of them turn over.
        if (watch.lot != lot) {
            watch.lot = lot;
            wants.reroll(m_want_library, who, now, 0.5f);
        }

        auto fire = [&](uint32_t want, uint32_t object = 0, int32_t number = 0) {
            WantEvent e;
            e.want = want;
            e.object = object;
            e.number = number;
            want_event(sim.guid, e);
        };
        if (earned > 0) {
            fire(want_ids::EarnAnyAmount, 0, static_cast<int32_t>(std::min<int64_t>(earned, INT32_MAX)));
            fire(want_ids::EarnAmount, 0, static_cast<int32_t>(std::min<int64_t>(earned, INT32_MAX)));
        }
        if (funds_changed && m_lot_funds) {
            const int32_t funds = static_cast<int32_t>(std::clamp<int64_t>(*m_lot_funds, 0, INT32_MAX));
            fire(want_ids::FundsAtLeast, 0, funds);
            fire(want_ids::FundsLessThan, 0, funds);
        }
        // Skills gained and lost, a point at a time.
        for (size_t i = 0; i < kSkills; ++i) {
            const int points = at(sim.person_data, kFirstSkill + i) / 100;
            const uint32_t skill = static_cast<uint32_t>(kFirstSkill + i);
            for (int p = watch.skill_points[i] + 1; p <= points; ++p) {
                fire(want_ids::GainSkillPoint, skill, p);
                fire(want_ids::ReachSkillLevel, skill, p);
                if (p >= 10) fire(want_ids::MaxSkill, skill, p);
            }
            if (points < watch.skill_points[i]) fire(want_ids::LoseSkillPoint, skill, points);
            watch.skill_points[i] = points;
        }
        // Needs met.
        if (w.motives_known) {
            for (const auto& [motive, want] : kNeedTriggers) {
                if (watch.motives[motive] < kNeedMet && w.motives[motive] >= kNeedMet) fire(want);
            }
            watch.motives = w.motives;
        }
        // Waking up turns everything over that isn't held; so does a new
        // morning for a Sim that didn't sleep.
        if (watch.sleeping && !sleeping) {
            fire(want_ids::SleepMinAmount);
            wants.reroll(m_want_library, who, now);
            watch.rolled_day = m_clock.day();
        } else if (!sleeping && watch.rolled_day != m_clock.day() && m_clock.hour() >= 6.0f) {
            wants.reroll(m_want_library, who, now);
            watch.rolled_day = m_clock.day();
        }
        watch.sleeping = sleeping;
        if (now - watch.six_hours >= 6.0) {
            watch.six_hours = now;
            fire(want_ids::SixHours);
        }
        // Wants whose time is up go, and empty slots fill.
        wants.refresh(m_want_library, who, now);
        // The meter slips back towards neutral.
        const double neutral = levels[2];
        if (wants.meter > neutral) wants.meter = std::max(neutral, wants.meter - levels[6] * kMeterDecay * game_hours);
        sim.person_data[kAspirationScore] = static_cast<int16_t>(SimWants::to_person_data(levels, wants.meter));
    }
}

void NeighborhoodView::want_event(uint32_t sim, const WantEvent& event)
{
    auto it = m_sim_wants.find(sim);
    if (it == m_sim_wants.end() || !m_want_library.loaded()) return;
    // The Sim as it is now.
    const Walker* walker = nullptr;
    VmObject* object = nullptr;
    for (const Walker& w : m_walkers) {
        auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (o != m_vm_objects.end() && o->second.guid == sim) {
            walker = &w;
            object = &o->second;
            break;
        }
    }
    if (!walker || !object || object->person_data.size() <= kRewardsEarned) return;
    char age = 'a';
    if (auto a = m_animated_sims.find(walker->model); a != m_animated_sims.end()) age = a->second.rig.age;
    WantProfile who = want_profile(*object, age, walker->motives_known ? walker->motives[3] : 0.0f);
    check_wants(who, *object);
    SimWants& wants = it->second;
    const auto outcomes = wants.handle(m_want_library, who, event, m_want_hours);
    auto& pd = object->person_data;
    for (const auto& o : outcomes) {
        // Points to spend on rewards, in tens; a fear takes them back.
        const int earned = std::clamp(pd[kRewardsEarned] + o.points / 10, static_cast<int>(pd[kRewardsSpent]), 32767);
        pd[kRewardsEarned] = static_cast<int16_t>(earned);
        const WantDefinition* d = m_want_library.find(o.want);
        log::info("Wants: {:08X}'s {} \"{}\" came true ({:+} aspiration points)", sim, o.fear ? "fear" : "want",
            d ? d->name : std::string("?"), o.points);
    }
    if (!outcomes.empty()) {
        pd[kAspirationScore] = static_cast<int16_t>(SimWants::to_person_data(m_want_library.levels(who.age), wants.meter));
        if (wants.meter <= 0) log::info("Wants: {:08X} has hit rock bottom (aspiration failure)", sim);
    }
}

void NeighborhoodView::want_bought(uint32_t guid, int price)
{
    if (!m_want_library.loaded()) return;
    WantEvent e;
    e.object = guid;
    e.number = price;
    if (const ObjectDefinition* def = m_definitions.find(guid)) {
        // What it is, from its names and its Build mode type.
        e.categories = want_categories(def->name, def->fields[objd_field::BuildType], def->fields[objd_field::BuildSubsort]);
    }
    if (m_buy_held && m_buy_held->guid == guid) {
        // The model's name says what it is too ("bedDoubleCheap").
        const auto more = want_categories(m_buy_held->resource, 0, 0);
        for (uint32_t c : more) {
            if (std::find(e.categories.begin(), e.categories.end(), c) == e.categories.end()) e.categories.push_back(c);
        }
    }
    for (const Walker& w : m_walkers) {
        if (!w.household) continue;
        auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (o == m_vm_objects.end() || !o->second.guid) continue;
        for (uint32_t want : {want_ids::BuyCategory, want_ids::BuyCategoryAny, want_ids::BuyCategoryAtLeast,
                 want_ids::BuyCategoryAtLeastAny, want_ids::BuyCategoryLessThan, want_ids::OwnCategory, want_ids::OwnCategories}) {
            WantEvent each = e;
            each.want = want;
            // Owning: one more of it.
            if (want == want_ids::OwnCategory || want == want_ids::OwnCategories) each.number = 1;
            want_event(o->second.guid, each);
        }
    }
}

void NeighborhoodView::fill_hud_wants(HudInfo& h, const VmObject& sim) const
{
    auto it = m_sim_wants.find(sim.guid);
    if (it == m_sim_wants.end()) return;
    h.wants_owner = sim.guid;
    h.female = at(sim.person_data, kGender) == 1;
    auto add = [&](const SimWants::Slot& s, bool fear) {
        HudInfo::Want w;
        w.fear = fear;
        w.serial = s.serial;
        w.fulfilled = s.fulfilled;
        if (!s.empty()) {
            const WantDefinition* d = m_want_library.find(s.want);
            w.empty = false;
            w.want = s.want;
            w.locked = s.locked;
            w.points = s.points;
            w.number = s.number;
            if (d) {
                w.name = d->name;
                w.string_set = d->string_set;
                w.primary_icon = d->primary_icon;
                w.secondary_icon = d->secondary_icon;
                w.power = d->level == WantDefinition::Level::Power;
                switch (d->subject) {
                case WantDefinition::Subject::Category:
                    w.category = s.object;
                    if (const WantCategory* c = m_want_library.category(s.object)) {
                        if (!w.primary_icon) w.primary_icon = c->primary_icon;
                        if (!w.secondary_icon) w.secondary_icon = c->secondary_icon;
                    }
                    break;
                case WantDefinition::Subject::Skill:
                    if (auto k = m_want_library.skills().find(static_cast<int>(s.object)); k != m_want_library.skills().end()) w.object = k->second;
                    break;
                case WantDefinition::Subject::Career:
                    if (auto c = m_want_library.careers().find(s.object); c != m_want_library.careers().end()) w.object = c->second;
                    break;
                case WantDefinition::Subject::Guid:
                    if (const ObjectDefinition* def = const_cast<ObjectDefinitions&>(m_definitions).find(s.object)) {
                        w.object = def->name;
                        // Wants about an object show the object where they have no icon.
                        if (!w.primary_icon) {
                            auto it = m_want_object_models.find(s.object);
                            if (it == m_want_object_models.end()) {
                                const auto models = object_model_names(m_resources, *def);
                                // The object as it's seen: a dish on its plate, else served,
                                // else its first real model (not the placeholder "nullModel").
                                std::string model;
                                for (const char* prefer : {"andplate", "serve", "eat", ""}) {
                                    for (const std::string& m : models) {
                                        if (m == "nullmodel" || m.find(prefer) == std::string::npos) continue;
                                        model = m;
                                        break;
                                    }
                                    if (!model.empty()) break;
                                }
                                it = m_want_object_models.emplace(s.object, model).first;
                            }
                            w.object_model = it->second;
                        }
                    }
                    break;
                default: break;
                }
            }
            if (s.sim) {
                if (auto c = m_hood_characters.find(s.sim); c != m_hood_characters.end()) w.sim = c->second;
            }
        }
        h.wants.push_back(std::move(w));
    };
    for (const auto& s : it->second.wants) add(s, false);
    for (const auto& s : it->second.fears) add(s, true);
}

bool NeighborhoodView::toggle_want_lock(bool fear, size_t slot)
{
    if (m_selected_sim < 0 || static_cast<size_t>(m_selected_sim) >= m_walkers.size()) return false;
    const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
    auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    if (o == m_vm_objects.end()) return false;
    auto it = m_sim_wants.find(o->second.guid);
    return it != m_sim_wants.end() && it->second.toggle_lock(fear, slot);
}

} // namespace genie
