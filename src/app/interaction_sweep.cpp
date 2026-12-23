// The interaction sweep: the lab's Sim does every interaction the open
// lot's objects offer it, one after another, as a player would ask for
// them, and what each one needed that genie can't do yet is written down.
//
// The game's scripts are run as they are, so what goes wrong is nearly
// always the engine under them: a primitive, or one of its modes, genie
// doesn't do yet (or only stands in for). The VM names those as the game's
// own editor does (SimAntics::on_gap); the sweep counts, for each, the
// interactions it showed up in, and ranks them, so the engine is finished
// in the order that makes the most of the game work.
//
// Written to the path given: a JSON line per interaction, then
// "<path>.summary.md" with the outcomes and the ranked gaps.

#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace genie {

namespace {

std::string lower_text(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string json(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) < 0x20) {
            out += std::format("\\u{:04x}", static_cast<int>(c));
            continue;
        }
        out += c;
    }
    return out + "\"";
}

// Interactions a sweep leaves alone: ones that take the Sim (or the
// family) off the lot or change the household for good.
bool left_alone(const std::string& name)
{
    const std::string n = lower_text(name);
    for (const char* skip : {"move out", "move in", "sell", "evict", "go to", "take a cab", "call cab", "transportation", "visit", "delete", "kill"}) {
        if (n.find(skip) != std::string::npos) return true;
    }
    return false;
}

constexpr double kSettle = 2.0;    // seconds after the lot opens before the first
constexpr double kNeverStarted = 15.0; // nothing happening this long: it didn't start
constexpr double kIdleDone = 1.5;   // idle this long after doing something: done
constexpr double kCancelAfter = 150.0; // still going: cancel it
constexpr double kResetAfter = 60.0;   // after the cancel: take it off the Sim

} // namespace

void NeighborhoodView::start_sweep(std::filesystem::path path)
{
    m_sweep = std::make_unique<Sweep>();
    m_sweep->path = std::move(path);
    m_sweep->out.open(m_sweep->path, std::ios::out | std::ios::trunc);
    if (!m_sweep->out) log::warn("Sweep: can't write {}", m_sweep->path.string());
    log::info("Sweep: every interaction on the lot, written to {}", m_sweep->path.string());
    m_vm.on_gap = [this](int16_t object, const std::string& gap) {
        if (!m_sweep) return;
        Sweep& s = *m_sweep;
        if (s.phase == Sweep::Phase::Listing) {
            ++s.check_gaps[gap];
            return;
        }
        const Walker* w = s.sim >= 0 && static_cast<size_t>(s.sim) < m_walkers.size() ? &m_walkers[static_cast<size_t>(s.sim)] : nullptr;
        if (s.phase == Sweep::Phase::Running && w && static_cast<int16_t>(w->object_id) == object) {
            ++s.item_gaps[gap];
        } else {
            ++s.background[gap];
        }
    };
}

void NeighborhoodView::sweep_list()
{
    Sweep& s = *m_sweep;
    // The Sim: the family's first adult.
    s.sim = -1;
    for (size_t i = 0; i < m_walkers.size() && s.sim < 0; ++i) {
        const auto it = m_animated_sims.find(m_walkers[i].model);
        if (m_walkers[i].household && it != m_animated_sims.end() && it->second.rig.age == 'a') s.sim = static_cast<int>(i);
    }
    if (s.sim < 0) s.sim = 0;
    const Walker& home = m_walkers[static_cast<size_t>(s.sim)];
    s.home_x = home.x;
    s.home_y = home.y;
    s.home_yaw = home.yaw;
    s.home_level = home.level;
    select_sim(s.sim);
    const Walker& w = m_walkers[static_cast<size_t>(s.sim)];
    const auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    set_script_globals();

    // Each object's pie menu as the Sim would see it, once per kind of
    // object (by model).
    std::set<std::string> seen;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    for (size_t k = 0; k < pickables.size(); ++k) {
        const Pickable& p = pickables[k];
        if (!p.object_id || !seen.insert(lower_text(p.resource)).second) continue;
        const auto owner = m_vm_objects.find(static_cast<int16_t>(p.object_id));
        if (owner == m_vm_objects.end() || owner->second.person) continue;
        for (const MenuEntry& e : m_interactions.entries(p.resource, true)) {
            m_vm.action_strings.clear();
            bool offered = true;
            if (e.guard && me != m_vm_objects.end() && owner->second.guid) {
                VmObject asking = me->second; // checks don't keep what they change
                constexpr size_t kHideInteraction = 50; // "only for scripts to push", as the pie menu takes it
                if (asking.data.size() > kHideInteraction) asking.data[kHideInteraction] = 0;
                const auto r = m_vm.run(e.guard, asking, owner->second, owner->second.id);
                offered = r != SimAntics::Result::False &&
                    !(asking.data.size() > kHideInteraction && asking.data[kHideInteraction] != 0);
                if (r == SimAntics::Result::Unknown) ++s.undecided;
            }
            if (!offered) {
                ++s.not_offered;
                continue;
            }
            auto add = [&](const std::string& name, std::vector<int16_t> args) {
                if (left_alone(name)) return;
                for (const SweepItem& i : s.items) {
                    if (i.pick == k && i.interaction == name) return;
                }
                s.items.push_back({k, p.resource, name, e.action, std::move(args)});
            };
            if (!m_vm.action_strings.empty()) {
                for (const SimAntics::ActionString& a : m_vm.action_strings) add(a.name, std::vector<int16_t>(a.args.begin(), a.args.end()));
            } else {
                add(e.name, {});
            }
        }
    }
    m_vm.action_strings.clear();
    log::info("Sweep: {} interactions on {} kinds of object ({} not offered by their checks, {} checks undecided)", s.items.size(),
        seen.size(), s.not_offered, s.undecided);
}

void NeighborhoodView::sweep_activity_ended(const Walker& w, const Activity& a, const std::string& how, int animations, int assumed,
    const std::vector<std::string>& reasons)
{
    if (!m_sweep || m_sweep->phase != Sweep::Phase::Running || m_sweep->sim < 0) return;
    if (&w != &m_walkers[static_cast<size_t>(m_sweep->sim)]) return;
    Sweep& s = *m_sweep;
    std::string entry = std::format("{}: {} ({} animations", a.name, how, animations);
    if (assumed) entry += std::format(", {} instructions taken to succeed", assumed);
    entry += ")";
    s.activities.push_back(entry);
    s.animations += animations;
    for (const std::string& r : reasons) {
        if (std::find(s.reasons.begin(), s.reasons.end(), r) == s.reasons.end()) s.reasons.push_back(r);
    }
}

void NeighborhoodView::sweep_finish_item()
{
    Sweep& s = *m_sweep;
    const SweepItem& item = s.items[s.next];
    Walker& w = m_walkers[static_cast<size_t>(s.sim)];

    // Anything left in the Sim's hand is noted, then put out of sight so
    // the next interaction starts with empty hands.
    std::vector<std::string> holding;
    for (auto it = m_script_held.begin(); it != m_script_held.end();) {
        if (it->second != static_cast<int16_t>(w.object_id)) {
            ++it;
            continue;
        }
        const Pickable* p = pickable_of(it->first);
        holding.push_back(p ? p->resource : std::format("object {}", it->first));
        const int16_t id = it->first;
        it = m_script_held.erase(it);
        m_script_held_bone.erase(id);
        hide_script_object(id);
    }

    std::string outcome;
    if (!s.began) {
        outcome = "never started";
    } else if (s.reset) {
        outcome = "stuck (taken off the Sim)";
    } else if (s.cancelled) {
        outcome = "ran too long (cancelled)";
    } else if (s.activities.empty()) {
        outcome = "no script ran";
    } else {
        outcome = "ended";
        for (const std::string& a : s.activities) {
            if (a.find("ended early") != std::string::npos || a.find("cut off") != std::string::npos) outcome = "ended early";
        }
    }
    if (!holding.empty()) outcome += ", left holding something";
    ++s.outcomes[outcome];

    const size_t n = s.next;
    for (const auto& [gap, count] : s.item_gaps) {
        s.by_gap[gap].insert(n);
        s.gap_hits[gap] += count;
    }
    if (s.out) {
        std::string gaps, acts, held, reasons;
        for (const auto& [gap, count] : s.item_gaps) gaps += std::format("{}{{\"gap\":{},\"times\":{}}}", gaps.empty() ? "" : ",", json(gap), count);
        for (const std::string& a : s.activities) acts += (acts.empty() ? "" : ",") + json(a);
        for (const std::string& h : holding) held += (held.empty() ? "" : ",") + json(h);
        for (const std::string& r : s.reasons) reasons += (reasons.empty() ? "" : ",") + json(r);
        s.out << std::format("{{\"object\":{},\"interaction\":{},\"outcome\":{},\"seconds\":{:.1f},\"animations\":{},\"scripts\":[{}],"
                             "\"gaps\":[{}],\"taken_to_succeed\":[{}],\"holding\":[{}],\"lab\":{}}}\n",
            json(item.object), json(item.interaction), json(outcome), s.clock - s.started, s.animations, acts, gaps, reasons, held,
            json(item.object + ":" + item.interaction));
        s.out.flush();
    }
    log::info("Sweep {}/{}: {} on {}: {}", n + 1, s.items.size(), item.interaction, item.object, outcome);
    s.results.push_back({n, outcome});
}

void NeighborhoodView::sweep_write_summary()
{
    Sweep& s = *m_sweep;
    std::filesystem::path path = s.path;
    path += ".summary.md";
    std::ofstream md(path, std::ios::out | std::ios::trunc);
    if (!md) {
        log::warn("Sweep: can't write {}", path.string());
        return;
    }
    const size_t total = s.results.size();
    md << std::format("# Interaction sweep\n\n{} interactions on this lot ({} more were not offered by their checks; {} checks "
                      "couldn't be worked out and were taken as offered).\n\n## Outcomes\n\n",
        total, s.not_offered, s.undecided);
    std::vector<std::pair<std::string, int>> outcomes(s.outcomes.begin(), s.outcomes.end());
    std::sort(outcomes.begin(), outcomes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (const auto& [o, n] : outcomes) md << std::format("- {}: {}\n", o, n);

    auto ranked = [&](const std::map<std::string, std::set<size_t>>& by) {
        std::vector<std::pair<std::string, size_t>> v;
        for (const auto& [gap, items] : by) v.emplace_back(gap, items.size());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second || (a.second == b.second && a.first < b.first); });
        return v;
    };
    md << "\n## What the interactions needed that genie can't do yet\n\n"
          "Ranked by how many interactions ran into it (the game's own names for its instructions).\n\n"
          "| Interactions | Times | Gap | For example |\n|---:|---:|---|---|\n";
    for (const auto& [gap, n] : ranked(s.by_gap)) {
        std::string examples;
        size_t shown = 0;
        for (size_t i : s.by_gap[gap]) {
            if (shown++ == 3) break;
            examples += std::format("{}{} on {}", examples.empty() ? "" : "; ", s.items[i].interaction, s.items[i].object);
        }
        std::string g = gap;
        std::replace(g.begin(), g.end(), '|', '/');
        md << std::format("| {} | {} | {} | {} |\n", n, s.gap_hits[gap], g, examples);
    }
    auto by_count = [](const std::map<std::string, int>& m) {
        std::vector<std::pair<std::string, int>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        return v;
    };
    md << "\n## In the pie menus' checks\n\n";
    for (const auto& [gap, n] : by_count(s.check_gaps)) md << std::format("- {}x {}\n", n, gap);
    md << "\n## In other objects' and Sims' scripts meanwhile\n\n";
    for (const auto& [gap, n] : by_count(s.background)) md << std::format("- {}x {}\n", n, gap);
    md << "\n## Every interaction\n\n| Object | Interaction | Outcome |\n|---|---|---|\n";
    for (const auto& [i, outcome] : s.results) md << std::format("| {} | {} | {} |\n", s.items[i].object, s.items[i].interaction, outcome);
    log::info("Sweep: done, {} interactions; summary in {}", total, path.string());
}

void NeighborhoodView::sweep_update(double dt)
{
    if (!m_sweep || m_sweep_done || m_selected < 0 || m_walkers.empty()) return;
    Sweep& s = *m_sweep;
    s.clock += dt;
    if (m_lot_intro) end_lot_intro();
    switch (s.phase) {
    case Sweep::Phase::Settling:
        if (s.clock < kSettle) return;
        s.phase = Sweep::Phase::Listing;
        sweep_list();
        s.phase = Sweep::Phase::Starting;
        return;
    case Sweep::Phase::Starting: {
        if (s.next >= s.items.size()) {
            sweep_write_summary();
            m_vm.on_gap = nullptr;
            m_sweep_done = true;
            return;
        }
        const SweepItem& item = s.items[s.next];
        s.began = s.cancelled = s.reset = false;
        s.idle = 0;
        s.animations = 0;
        s.activities.clear();
        s.reasons.clear();
        s.item_gaps.clear();
        s.started = s.clock;
        s.phase = Sweep::Phase::Running;
        select_sim(s.sim);
        Walker& w = m_walkers[static_cast<size_t>(s.sim)];
        const auto way_home = m_walk_map.find_path(w.level, {w.x, w.y}, s.home_level, {s.home_x, s.home_y});
        const bool stuck = std::hypot(w.x - s.home_x, w.y - s.home_y) > 0.5f &&
            (way_home.empty() || way_home.back().level != s.home_level ||
                std::hypot(way_home.back().x - s.home_x, way_home.back().y - s.home_y) > 0.5f);
        if (stuck) {
            // Left somewhere it can't walk from (a ghost's haunting jumps
            // through furniture): back to where it started, so the rest
            // of the sweep isn't stuck with it.
            log::info("Sweep: the Sim is stuck at ({:.1f}, {:.1f}); back to ({:.1f}, {:.1f})", w.x, w.y, s.home_x, s.home_y);
            w.x = s.home_x;
            w.y = s.home_y;
            w.yaw = s.home_yaw;
            w.level = s.home_level;
            w.path.clear();
            w.next = 0;
            w.seated_in = 0;
            w.got_in_from.reset();
            place_walker(w);
        }
        log::info("Sweep {}/{}: {} on {}", s.next + 1, s.items.size(), item.interaction, item.object);
        go_to_object(item.pick, item.interaction, item.tree, s.sim, item.args);
        return;
    }
    case Sweep::Phase::Running: {
        Walker& w = m_walkers[static_cast<size_t>(s.sim)];
        const bool busy = w.activity || w.walking() || w.pending_tree || w.queued || !w.later.empty();
        if (busy) {
            s.began = true;
            s.idle = 0;
        } else {
            s.idle += dt;
        }
        const double running = s.clock - s.started;
        bool done = (s.began && s.idle >= kIdleDone) || (!s.began && running >= kNeverStarted);
        if (!done && busy && !s.cancelled && running >= kCancelAfter) {
            s.cancelled = true;
            s.cancelled_at = s.clock;
            select_sim(s.sim);
            w.later.clear();
            cancel_action(0);
        }
        if (!done && busy && s.cancelled && s.clock - s.cancelled_at >= kResetAfter) {
            // Still at it: off the Sim, where it stands.
            s.reset = true;
            w.later.clear();
            w.queued.reset();
            w.pending_tree = 0;
            w.path.clear();
            w.next = 0;
            if (w.activity) end_activity(w);
            w.activity.reset();
            place_walker(w);
            done = true;
        }
        if (!done) return;
        sweep_finish_item();
        ++s.next;
        s.phase = Sweep::Phase::Starting;
        return;
    }
    case Sweep::Phase::Listing: return;
    }
}

} // namespace genie
