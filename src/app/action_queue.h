#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <utility>

namespace genie {

// How many actions a Sim's queue holds, the one being done included.
inline constexpr size_t kActionQueueLimit = 8;

// Adds `action` to the end of a Sim's queue of waiting actions, which has
// `ahead` more before it (the one being done, one a script handed over to).
// The player's orders come before the Sim's own ideas: those still waiting
// are dropped, and none is added behind the player's. False when it isn't
// added (the queue is full, or free will gave way to the player).
// `Action` has a bool `autonomous`.
template <typename Action>
bool add_to_action_queue(std::deque<Action>& queue, Action action, size_t ahead)
{
    if (!action.autonomous) {
        std::erase_if(queue, [](const Action& a) { return a.autonomous; });
    } else if (std::any_of(queue.begin(), queue.end(), [](const Action& a) { return !a.autonomous; })) {
        return false;
    }
    if (ahead + queue.size() >= kActionQueueLimit) return false;
    queue.push_back(std::move(action));
    return true;
}

} // namespace genie
