#include "test_framework.h"

#include "app/action_queue.h"

#include <deque>
#include <string>

using namespace genie;

namespace {

struct Act {
    std::string name;
    bool autonomous = false;
};

} // namespace

TEST_CASE("action queue keeps the player's orders in turn, up to the game's limit")
{
    std::deque<Act> q;
    // One action is being done; seven more fit behind it.
    for (int i = 0; i < 7; ++i) CHECK(add_to_action_queue(q, Act{std::to_string(i)}, 1));
    CHECK(q.size() == 7);
    CHECK(!add_to_action_queue(q, Act{"too many"}, 1));
    CHECK(q.front().name == "0");
    CHECK(q.back().name == "6");
    // A script's hand-over waiting as well takes one more place.
    q.pop_back();
    CHECK(!add_to_action_queue(q, Act{"x"}, 2));
}

TEST_CASE("action queue: the player's orders take the place of free will")
{
    std::deque<Act> q;
    CHECK(add_to_action_queue(q, Act{"Watch TV", true}, 1));
    CHECK(add_to_action_queue(q, Act{"Read", true}, 1));
    CHECK(q.size() == 2);
    CHECK(add_to_action_queue(q, Act{"Eat", false}, 1));
    CHECK(q.size() == 1);
    CHECK(q.front().name == "Eat");
    // Nor does free will queue behind the player's orders.
    CHECK(!add_to_action_queue(q, Act{"Nap", true}, 1));
    CHECK(q.size() == 1);
}
