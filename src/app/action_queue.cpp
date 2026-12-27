// The Sims' action queues: what each is doing, then what it's been told to
// do (or has thought of doing itself) in turn. The picked Sim's queue shows
// in the top left corner of Live mode (LiveHud), where a click cancels one.

#include "app/action_queue.h"
#include "app/neighborhood_view.h"

#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <utility>

namespace genie {

bool NeighborhoodView::busy(const Walker& w) const
{
    return w.activity || w.suspended || w.walking() || w.face || w.pending_tree != 0 || w.social_with != 0 || w.queued;
}

void NeighborhoodView::start_queued(Walker& w, Walker::Queued action)
{
    w.autonomous = action.autonomous;
    w.cancelling = false;
    if (action.hidden) {
        // Nothing to walk to: its script starts here (and takes the Sim
        // where it goes).
        if (w.activity) end_activity(w);
        w.path.clear();
        w.next = 0;
        w.face = false;
        w.action = action.action;
        w.pending_tree = action.tree;
        w.pending_args = std::move(action.args);
        w.pending_object = SIZE_MAX;
        w.pending_hidden = action.hidden;
        start_activity(w);
        return;
    }
    // In a pool, for something out of it, or the other way round.
    if (across_water(w, action)) {
        const std::string name = action.walk ? "Go Here" : action.action;
        // (Once: a Sim the ladder didn't help would go to it for ever.)
        if (action.by_ladder || !go_by_ladder(w, std::move(action))) log::info("No way to {}: no ladder it can take", name);
        return;
    }
    if (action.sim) approach_sim(w, action.sim, action.action);
    else if (action.walk) walk_to(w, action.level, action.x, action.y);
    else go_to_object(action.object, action.action, action.tree, static_cast<int>(&w - m_walkers.data()), std::move(action.args));
}

bool NeighborhoodView::is_pool_ladder(std::string_view model)
{
    std::string name(model);
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name.starts_with("poolladder");
}

bool NeighborhoodView::across_water(const Walker& w, const Walker::Queued& action) const
{
    const auto water = [&](int level, float x, float y) { return m_walk_map.water(level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y))); };
    bool there = false;
    if (action.walk) {
        there = water(action.level, action.x, action.y);
    } else if (action.sim) {
        const auto other = std::ranges::find_if(m_walkers, [&](const Walker& o) { return o.object_id == action.sim; });
        if (other == m_walkers.end()) return false;
        there = swimming(*other);
    } else {
        const auto pickables = m_selected < 0 ? m_lot_pickables.end() : m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
        if (pickables == m_lot_pickables.end() || action.object >= pickables->second.size()) return false;
        const Pickable& p = pickables->second[action.object];
        if (is_pool_ladder(p.resource)) return false; // reached from either side
        there = water(m_walk_map.level_at(p.local.m[12], p.local.m[13], p.local.m[14]), p.local.m[12], p.local.m[13]);
    }
    return there != swimming(w);
}

void NeighborhoodView::queue_action(Walker& w, Walker::Queued action)
{
    if (!action.sim && !action.walk && !action.hidden && run_at_once(w, action.object, action.action, action.tree, action.args)) return;
    if (!busy(w) && w.later.empty()) {
        start_queued(w, std::move(action));
        return;
    }
    const bool player = !action.autonomous;
    const std::string name = action.walk ? "Go Here" : action.action;
    const size_t ahead = 1 + (w.queued ? 1 : 0);
    if (!add_to_action_queue(w.later, std::move(action), ahead)) {
        log::info("{} not queued: the queue is full", name);
        return;
    }
    log::info("Queued {} ({} waiting)", name, w.later.size());
    // The player's order: what the Sim set off to do of its own accord stops
    // for it. (What it's doing winds down at its next chance: run_action_queues.)
    if (player && w.autonomous && !w.activity && w.walking()) {
        w.path.clear();
        w.next = 0;
        w.face = false;
        w.social_with = 0;
        w.pending_tree = 0;
        w.pending_args.clear();
        w.action.clear();
    }
}

void NeighborhoodView::wind_down(Walker& w)
{
    if (!w.activity) return;
    Activity& a = *w.activity;
    if (a.getting_out) return;
    if (a.thread) {
        // The script's idling ends (Idle for Input sees there's more to do).
        if (!a.thread->done) {
            // (Not before it's got going: a script that never animates is
            // worked out ahead instead, which an interrupted one isn't.)
            if (a.thread->animations == 0 && a.elapsed < 3.5) return;
            if (!a.thread->interrupted) log::info("{}: winding down for what's queued", a.name);
            a.thread->interrupted = true;
            return;
        }
        // Left seated (or lying down) by its script: get up first. (Other
        // finished scripts end on their own once their animation is done.)
        if (a.holding && !get_up(w)) end_activity(w);
        return;
    }
    // Worked out ahead: what loops or holds a pose ends now; the rest plays out.
    if (a.looping || a.holding) end_activity(w);
    // A long social leaves out the rounds still to come, for both of them,
    // and comes to its end (a make out's last kiss, trading places and
    // stepping back from Punch U).
    else if (a.with_sim) {
        const auto shorten = [&](Activity& social) {
            auto& steps = social.plan.steps;
            if (social.step + 1 >= steps.size()) return;
            steps.erase(std::remove_if(steps.begin() + static_cast<std::ptrdiff_t>(social.step) + 1, steps.end(),
                            [](const SimAntics::PlanStep& s) { return s.sim_animation.find("-loop") != std::string::npos; }),
                steps.end());
        };
        shorten(a);
        Walker* other = walker_by_id(a.with_sim);
        if (other && other->activity && other->activity->with_sim == w.object_id) shorten(*other->activity);
    }
}

void NeighborhoodView::run_action_queues()
{
    for (Walker& w : m_walkers) {
        // What an interaction pushed for the Sim to do first: it waits,
        // and the Sim does that now.
        if (w.activity && !w.suspended && w.queued && w.queued->continuation) {
            log::info("{}: waits for {}", w.activity->name, w.queued->action);
            w.suspended = std::move(w.activity);
            w.activity.reset();
        }
        // At work, and idling: anything else it's asked to do comes first (a
        // cashier's Sell, once a customer is at the register), then work
        // goes on.
        if (w.activity && w.activity->job && !w.suspended && (w.queued || !w.later.empty()) && w.activity->thread && !w.activity->thread->done &&
            w.activity->thread->wait.for_input && !w.activity->routing && !w.activity->animation_wait) {
            if (!w.queued) {
                w.queued = std::move(w.later.front());
                w.later.pop_front();
            }
            log::info("{}: stops for {}", w.activity->name, w.queued->action);
            w.suspended = std::move(w.activity);
            w.activity.reset();
        }
        if (w.suspended && !w.activity && w.queued && (w.queued->continuation || w.suspended->job)) {
            if (taxi_to_come(w)) continue;
            Walker::Queued next = std::move(*w.queued);
            w.queued.reset();
            start_queued(w, std::move(next));
            continue;
        }
        // Done (or it couldn't be): the interaction that waited goes on,
        // the Sim staying as that left it (in its seat).
        const bool child_done = !w.activity || (w.activity->thread && w.activity->thread->done && w.activity->holding);
        if (w.suspended && child_done && !w.walking() && !w.face && w.pending_tree == 0 && !w.queued) {
            Activity parent = std::move(*w.suspended);
            w.suspended.reset();
            if (w.activity) {
                Activity& pose = *w.activity;
                pose.thread = std::move(parent.thread);
                pose.name = parent.name;
                pose.tree = parent.tree;
                pose.object = parent.object;
                pose.instance = parent.instance;
                pose.job = parent.job;
                pose.wait_left = parent.wait_left;
                pose.animation_wait = false;
                pose.routing = false;
                pose.no_route = false;
                w.action = parent.name;
            } else {
                w.activity = std::move(parent);
                w.action = w.activity->name;
            }
            log::info("{}: goes on", w.activity->name);
        }
        if (!w.activity) w.cancelling = false;
        // Something waits: what the Sim is doing ends at its next chance
        // rather than going on (sitting, idling) for ever.
        if (w.activity && !w.activity->job && !w.later.empty()) wind_down(w);
        // What a script queued for a Sim doing nothing (an oven calling back
        // the Sim who left a pastry baking): started now. It waited for an
        // activity to end that never came, and the pastry burned.
        if (!w.activity && w.queued && !w.walking() && !w.face && w.pending_tree == 0 && w.social_with == 0) {
            Walker::Queued next = std::move(*w.queued);
            w.queued.reset();
            start_queued(w, std::move(next));
            continue;
        }
        if (busy(w)) continue;
        // At work: its job's own script, on itself.
        if (w.job_tree) {
            Walker::Queued job;
            job.object = SIZE_MAX;
            job.hidden = static_cast<int16_t>(w.object_id);
            job.action = "Work";
            job.tree = std::exchange(w.job_tree, uint16_t{0});
            job.autonomous = true;
            start_queued(w, std::move(job));
            if (w.activity) w.activity->job = true;
            continue;
        }
        w.autonomous = false;
        if (w.later.empty()) {
            // Nothing to do, in a pool: it swims on. (Told to go somewhere in
            // the water, a Sim stood there upright once it had got there.)
            if (w.swim && swimming(w)) {
                start_queued(w, *w.swim);
                if (!w.activity) w.swim.reset();
            }
            continue;
        }
        Walker::Queued next = std::move(w.later.front());
        w.later.pop_front();
        start_queued(w, std::move(next));
    }
    count_uses();
}

void NeighborhoodView::count_uses()
{
    constexpr size_t kUseCount = 62;
    std::unordered_map<int16_t, int16_t> uses;
    if (m_selected >= 0) {
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        for (Walker& w : m_walkers) {
            size_t at = SIZE_MAX;
            // (A Sim its script left where it is, in a seat, isn't using it
            // any more: a taxi's rider, once in.)
            if (w.activity) at = w.activity->thread && w.activity->thread->done ? SIZE_MAX : w.activity->object;
            else if (w.pending_tree != 0) at = w.pending_object;
            if (at < pickables.size()) ++uses[static_cast<int16_t>(pickables[at].object_id)];
            else if (!w.activity && w.pending_tree != 0 && w.pending_hidden) ++uses[w.pending_hidden];
            // Also what its script made and runs the scripts of (the laugh at
            // a painting, an object that goes away once nobody uses it: it
            // was gone after a while, and with it the count of how long to
            // laugh, so the laughing never ended).
            if (!w.activity || !w.activity->thread || w.activity->thread->done) continue;
            const auto& stack = w.activity->thread->stack;
            std::set<int16_t>& working = w.activity->working_on;
            for (const SimAntics::Frame& f : stack) {
                if (m_script_objects.contains(f.stack_object)) working.insert(f.stack_object);
            }
            std::erase_if(working, [&](int16_t id) {
                const auto o = m_vm_objects.find(id);
                return o == m_vm_objects.end() || std::ranges::none_of(stack, [&](const SimAntics::Frame& f) { return f.private_group == o->second.private_group; });
            });
            for (const int16_t id : working) ++uses[id];
        }
    }
    for (const int16_t id : m_used_objects) {
        auto o = m_vm_objects.find(id);
        if (o != m_vm_objects.end() && o->second.data.size() > kUseCount && !uses.count(id)) o->second.data[kUseCount] = 0;
    }
    m_used_objects.clear();
    for (const auto& [id, n] : uses) {
        auto o = m_vm_objects.find(id);
        if (o == m_vm_objects.end() || o->second.person || o->second.data.size() <= kUseCount) continue;
        o->second.data[kUseCount] = n;
        m_used_objects.push_back(id);
    }
}

void NeighborhoodView::cancel_action(size_t index)
{
    if (m_selected_sim < 0 || static_cast<size_t>(m_selected_sim) >= m_walkers.size()) return;
    Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
    const std::vector<HudInfo::Action> shown = action_queue(w);
    if (index >= shown.size()) return;
    log::info("Cancelled {}", shown[index].name);
    size_t k = index;
    if (shown.front().active) {
        if (k == 0) {
            if (w.activity) {
                // Winds down as the game does: its idling ends, a seated Sim gets up.
                Activity& a = *w.activity;
                w.cancelling = true;
                if (a.thread && !a.thread->done) a.thread->interrupted = true;
                else if (a.getting_out) {
                } else if (!(a.holding && get_up(w))) end_activity(w);
            } else {
                // On its way there: stops where it is.
                w.path.clear();
                w.next = 0;
                w.face = false;
                w.social_with = 0;
                w.pending_tree = 0;
                w.pending_args.clear();
                w.action.clear();
            }
            return;
        }
        --k;
    }
    if (w.queued) {
        if (k == 0) {
            w.queued.reset();
            return;
        }
        --k;
    }
    if (k < w.later.size()) w.later.erase(w.later.begin() + static_cast<std::ptrdiff_t>(k));
}

std::vector<NeighborhoodView::HudInfo::Action> NeighborhoodView::action_queue(const Walker& w) const
{
    std::vector<HudInfo::Action> out;
    const std::vector<Pickable>* pickables = nullptr;
    if (m_selected >= 0) {
        if (auto it = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id); it != m_lot_pickables.end()) pickables = &it->second;
    }
    // What an action is with: an object's model, or a Sim's portrait.
    auto with = [&](HudInfo::Action& a, size_t object) {
        if (!pickables || object >= pickables->size()) return;
        const Pickable& p = (*pickables)[object];
        for (const Walker& other : m_walkers) {
            if (other.object_id == p.object_id && !other.character.empty()) {
                a.character = other.character;
                return;
            }
        }
        a.model = p.resource;
    };
    // A social: the other Sim's portrait.
    auto with_sim = [&](HudInfo::Action& a, uint16_t id) {
        for (const Walker& other : m_walkers) {
            if (other.object_id == id && !other.character.empty()) a.character = other.character;
        }
    };
    auto add = [&](const Walker::Queued& q) {
        HudInfo::Action a;
        a.walk = q.walk;
        a.name = q.walk ? "Go Here" : q.action;
        a.autonomous = q.autonomous;
        if (q.sim) with_sim(a, q.sim);
        else if (!q.walk) with(a, q.object);
        out.push_back(std::move(a));
    };
    // What it's doing now: an interaction, or on its way to one (or to a spot).
    if (w.activity || w.walking() || w.face || w.pending_tree) {
        HudInfo::Action a;
        a.active = true;
        a.autonomous = w.autonomous;
        a.cancelled = w.cancelling;
        if (w.activity) {
            a.name = w.activity->name;
            if (w.activity->with_sim) with_sim(a, w.activity->with_sim);
            else with(a, w.activity->object);
        } else if (w.pending_tree || !w.action.empty()) {
            a.name = w.action;
            if (w.social_with) with_sim(a, w.social_with);
            else with(a, w.pending_object);
        } else {
            a.walk = true;
            a.name = "Go Here";
        }
        out.push_back(std::move(a));
    }
    if (w.queued) add(*w.queued);
    for (const Walker::Queued& q : w.later) add(q);
    return out;
}

} // namespace genie
