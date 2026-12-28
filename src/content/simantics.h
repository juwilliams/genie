#pragma once

#include "content/behavior.h"
#include "content/object_state.h"
#include "content/resource_index.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace genie {

// The game's behaviour scripts and constants, by group and id.
class BehaviorLibrary {
public:
    explicit BehaviorLibrary(const ResourceIndex& resources) : m_resources(resources) {}
    const Behavior* behavior(uint32_t group, uint16_t id);
    const BehaviorConstants* constants(uint32_t group, uint16_t id);
    // The group of the shared ("semi-global") scripts an object group names; 0 if none.
    uint32_t semi_global_group(uint32_t group);
    // The id of the script named `name` in a group; 0 if none.
    uint16_t find_by_name(uint32_t group, const std::string& name);
    // An object's function table (OBJf): for each function (clean, sit,
    // dispose, ...) its check script and its action script, 0 when none.
    const std::vector<std::pair<uint16_t, uint16_t>>& functions(uint32_t group, uint32_t instance);
    // An entry of a text list (STR#); empty when there's none.
    std::string text(uint32_t group, uint16_t table, uint16_t index);
    // Where Sims stand to use an object (its SLOT's routing slots, in order):
    // an offset in the object's space (mostly none), the sides they may come
    // from, how far off, and which way to face.
    struct RoutingSlot {
        float x = 0, y = 0, z = 0;
        uint32_t flags = 0; // 1 front, 2 front-right, ... 128 front-left (eighths round); 256 any turn
        float min_proximity = 0, max_proximity = 1, optimal_proximity = 1; // tiles
        // The container slot of the object a Sim snapped to this slot goes
        // into (a seat), -1 for none: the Sim stands at the slot instead.
        int snap_target = -1;
        // Snapping to it turns the Sim to the slot's facing (else it keeps its own).
        bool snap_to_direction() const { return (flags & 0x1000) != 0; }
        int facing = -2;    // -2 toward the object, -1 away, -3 any; 0-7 eighths round from the object's front
        // The bones in the object's model that mark the exact spots to stand
        // on (each faces the way the Sim should), lowercase; empty when the
        // slot is placed by its offset and proximities alone.
        std::vector<std::string> bones;
    };
    const std::vector<RoutingSlot>& routing_slots(uint32_t group, uint32_t instance) { return slots(group, instance, 3); }
    // A SLOT's entries of one type (0: where things are put on it, 3: routing).
    const std::vector<RoutingSlot>& slots(uint32_t group, uint32_t instance, uint16_t type);

private:
    const ResourceIndex& m_resources;
    // genie's own changes to a few of the game's scripts, made as they load.
    static void house_rules(uint32_t group, uint16_t id, Behavior& b);
    std::unordered_map<uint64_t, std::optional<Behavior>> m_behaviors;
    std::unordered_map<uint64_t, std::optional<BehaviorConstants>> m_constants;
    std::unordered_map<uint32_t, uint32_t> m_semi_globals;
    std::unordered_map<uint32_t, std::vector<uint16_t>> m_ids_by_group; // scripts, filled on first use
    std::unordered_map<uint64_t, std::vector<std::pair<uint16_t, uint16_t>>> m_functions;
    std::unordered_map<uint64_t, std::vector<std::string>> m_texts;
    std::unordered_map<uint64_t, std::vector<RoutingSlot>> m_slots;
};

// An object as the script engine sees it: its saved numbers, its
// definition and where its scripts live.
struct VmObject {
    int16_t id = 0;
    uint32_t guid = 0;
    std::array<uint16_t, 108> definition{};
    uint32_t private_group = 0; // the object's own scripts (ids 0x1000-0x1FFF)
    uint32_t semi_group = 0;    // its shared scripts (ids 0x2000 and up)
    std::vector<int16_t> attributes, semi_attributes, data;
    std::vector<int16_t> person_data; // Sims only; empty when not known
    bool person = false;
    std::array<int16_t, 8> temps{};
    uint32_t definition_instance = 0; // its definition's id, which its function table (OBJf) shares
    int16_t part_of = 0; // a multi-tile object's part the lot didn't save: the part it goes with
    // What it holds in its container slots (a Sim's hands, a counter's top),
    // by slot number, 0 for empty; and what holds it, if anything.
    std::vector<int16_t> slot_contents;
    int16_t container = 0;
    int container_slot = -1;
    // A Sim's needs by the game's motive numbers (-100 to 100), and how its
    // interactions are changing them: points an hour, up to a limit.
    std::array<float, 16> motives{};
    bool motives_known = false;
    struct MotiveChange {
        float per_hour = 0, limit = 0;
        bool active = false;
    };
    std::array<MotiveChange, 16> motive_changes{};
    // Its object arrays (Array Operation; the data owners "Object Array
    // Iterator Index/Data" and "Element At Temp"), by number, and each
    // one's iterator.
    std::vector<std::vector<int16_t>> arrays;
    std::vector<int16_t> array_iterators;
};

// An entry of a script's animation list as the names it holds: entries can
// carry a note of what the animation is for ("a-react-laughStrong-start-standing(reaction)"),
// and can list several that go together ("a2o-snackBag-grasp, a2o-snackBag-carry(carry)":
// the hand and the arm). The notes and spaces go, commas stay.
std::string animation_entry(std::string_view entry);

// Runs behaviour scripts three ways: to completion, as the game does for
// checks that can't wait (whether an interaction is offered), where anything
// it can't do yet makes the answer Unknown rather than a guess; ahead of
// time, to list an interaction's animations (plan); and live, as a Sim's
// thread that runs until it has to wait (an animation, a sleep, idling,
// walking to a spot) and is picked up again when the wait is over.
class SimAntics {
public:
    enum class Result { True, False, Unknown };

    using ObjectLookup = std::function<VmObject*(int16_t id)>;
    SimAntics(BehaviorLibrary& library, ObjectLookup objects) : m_library(library), m_objects(std::move(objects)) {}

    // Runs `tree` as `me`, with the code of `owner` (whose groups the ids
    // resolve in) and `stack_object` as the stack object.
    Result run(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, std::span<const int16_t> args = {});
    // Runs a check of `group` as a copy of `me`, and leaves whatever script
    // is running as it was (what a script does can set off a check).
    Result check(uint32_t group, uint16_t tree, VmObject me, std::span<const int16_t> args);
    // What the last run's check offered by name (Add/Change the Action
    // String): for each, the pie menu's text ("Have Dinner.../Mac and
    // Cheese") and the arguments the action is run with (the object it's
    // about, then the temps).
    struct ActionString {
        std::string name;
        std::array<int16_t, 4> args{};
        // What its tokens are filled in from ("Greet $NameLocal:2").
        std::vector<int16_t> locals;
        uint32_t private_group = 0;
    };
    std::vector<ActionString> action_strings;

    // An interaction's action, worked out ahead of time: the animations it
    // plays, in order. Instructions that can't be run yet are taken to
    // succeed, and anything that would wait (an animation, a sleep) is taken
    // to have finished, so a script that loops until a need is met is cut off
    // after a while (`complete` false), its last animation the loop.
    struct PlanStep {
        // The Sim's animation ("a2o-bed-getin"), empty for a step where only
        // the object moves (it then starts with the Sim's next step).
        std::string sim_animation;
        std::string object_animation; // the object's part, empty if none
        int16_t object = 0;           // the object playing it
        bool mirrored = false;        // played left for right
        bool backwards = false;       // the object's, played from its end (a flower standing up again)
        bool on_its_own = false;      // the object's: nothing waits for it to end
        int16_t ik_object = 0;        // the object its hand targets may be keyed from
        // Where a hand target keyed from the IK object's "jig" (a node no
        // model has: the game makes it) sits: on this object, at its slot
        // `ik_jig_slot` (-1: its root). A reach's: the chess piece taken, or
        // the board's square one is put on. 0: on the IK object itself.
        int16_t ik_jig = 0;
        int ik_jig_slot = -1;
    };
    struct Plan {
        std::vector<PlanStep> steps;
        size_t assumed = 0;    // instructions taken to succeed without being run
        bool complete = false; // the script ran to its end
        std::string stopped;   // why it was cut off
    };
    // An animation's name: entry `index` of text list `table` in `group`.
    using AnimationNames = std::function<std::string(uint32_t group, uint16_t table, uint16_t index)>;
    Plan plan(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, AnimationNames names,
        size_t max_steps = 16);

    // What Dialog shows: text for the notification tray, or a question.
    struct Notification {
        enum class Kind { Show, Modify, Append, Stop } kind = Kind::Show;
        int style = 1;            // the TNS style: 0 Sim, 1 System, 2 System Dialog, 3 Birthday, 4 Sim about an object
        int id = 0;               // Modify, Append, Stop: the one to change (as Show returned it)
        std::string text;
        int16_t me = 0, stack_object = 0;
        uint32_t private_group = 0, semi_group = 0; // where its other strings are
        std::vector<int16_t> locals, args;
        std::array<int16_t, 8> temps{};
        int priority = 0, timeout = 0;
    };

    // A running script's place: what it runs, where it is and its own values.
    struct Frame {
        const Behavior* code = nullptr;
        size_t node = 0;
        std::vector<int16_t> locals, args;
        int16_t stack_object = 0;
        uint32_t private_group = 0, semi_group = 0;
        uint32_t group = 0; // where this script came from
        bool returns_true = false; // run for the engine: true to its caller whatever it returns
    };
    // What a live thread is waiting for; the engine does it, then calls finish_wait.
    enum class WaitKind { None, Animate, Ticks, Idle, Route, Food, Question };
    struct Wait {
        WaitKind kind = WaitKind::None;
        PlanStep animation; // Animate: the Sim's and/or the object's animation
        int16_t object = 0; // Route: the object to go to
        int slot = -1;      // Route: its routing slot; -1 a spot by it
        std::optional<BehaviorLibrary::RoutingSlot> spot; // Route: that slot, when the object has it
        bool shared = false; // one of the slots every object shares: anywhere in its range will do
        bool exact = false; // on one of its marked spots, not just near it (house_rules)
        int ticks = 0;      // Ticks, Idle: how many game ticks
        bool for_input = false; // Idle: until there's something else to do (Idle for Input)
        std::array<int, 4> food{}; // Food (the player asked how much to buy): the units the family has, a unit's cost, the delivery's, the fridges' room
        // Question (the player asked something): the message, its title and its
        // buttons as the scripts have them, tokens and all; and where which
        // one was pressed goes besides whether it was the first (-1 nowhere).
        std::shared_ptr<const Notification> question;
        std::string title;
        std::vector<std::string> buttons;
        int answer_temp = -1;
        bool rerun = false; // the instruction runs again afterwards (it waits for something to change)
        uint16_t event_tree = 0; // Animate: the script the animation's events call (0 for none)
        // Animate, for a reach that plays its own animation: what it takes
        // into the hand (or the object it puts what's held on, and the slot),
        // done at the animation's "event=0" or, failing that, as it ends.
        bool reach_pending = false;
        bool reach_put = false;
        int16_t reach_target = 0;
        int reach_slot = 0;
    };
    // A Sim doing an interaction: its stack of scripts and what it waits for.
    struct Thread {
        int16_t me = 0;
        std::vector<Frame> stack;
        Wait wait;
        bool done = false;
        bool result = false;      // how the action ended, once done
        bool interrupted = false; // asked to stop: its idling ends and it winds down
        std::string error;        // why it ended early, if it did
        size_t assumed = 0;       // instructions taken to succeed without being run
        std::vector<std::string> assumed_reasons; // the first few, for the log
        size_t steps_since_wait = 0;
        size_t animations = 0;    // animations it has asked for
        // It pushed an interaction for its Sim to carry on with (Push
        // Interaction as a continuation), and then handed over to it at an
        // Idle for Input that lets pushes in: it ends there.
        bool continued = false, handed_over = false;
        int16_t taken = 0; // what a reach played as an animation took into the hand (for its carry)
        bool waiting() const { return !done && wait.kind != WaitKind::None; }
    };
    // Starts `tree` as `me` (with the code of `owner`) and runs it until it waits or ends.
    Thread start(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, std::span<const int16_t> args = {});
    // Ends the thread's wait with the waiting instruction's result, and runs on.
    void finish_wait(Thread& thread, bool result = true);
    // An event of the animation the thread waits on (an "event=N" marker):
    // runs the script the animation named for its events, with the event's
    // number as its parameter. Object animations that script asks for come
    // back (they play alongside; nothing waits for them).
    std::vector<PlanStep> run_event(Thread& thread, int16_t event);
    // An object's animation has run out: the script its Animate Object named
    // for events hears 9999 ("ended"), at once, on a scratch thread. The
    // animations it starts in turn, to be played.
    std::vector<PlanStep> object_animation_ended(int16_t object);
    // The take or put of a reach the thread's animation waits on, now (at
    // the animation's event that says so); nothing if none is waiting.
    void finish_reach(Thread& thread);
    // Puts `id` in a container slot of `container` (0: takes it out of
    // whatever holds it).
    void contain(int16_t id, int16_t container, int slot);
    // Runs an object's set-up script (its function table's first entry), as
    // the game does when an object is made: to its end or its first wait.
    void run_init(int16_t id);
    // What follows an object's Init as it's made: its main script is to
    // start, and a multi-tile object gets its parts, each set up the same.
    void start_made(int16_t id, bool set_up = false);
    // The player's answer to a Question, by the button's place.
    void answer_question(Thread& t, int button);
    // The objects put away in an inventory (`whose`, `owner`: a family's,
    // by its number) as tokens of `token_guid`, taken out of it: each
    // one's GUID and attributes. (A shop's groceries, brought home.)
    std::vector<std::pair<uint32_t, std::vector<int16_t>>> take_objects(int whose, int owner, uint32_t token_guid);
    // Makes an object (create_object) in Sim `sim`'s hand, set up by its
    // Init, its main to start; its id.
    std::optional<int16_t> make_in_hand(uint32_t guid, int16_t sim);
    // The same out of the world: a controller that's never on show.
    std::optional<int16_t> make_away(uint32_t guid);
    // Runs an object's entry `entry` of its function table (33: "Start
    // Live Mode", which the game runs for every object as a lot is played:
    // a dining chair at a table pushes itself in) to its end, on a scratch
    // thread. Animations it asks for are handed to `animate` and taken as
    // played; other waits as over.
    void run_entry(int16_t id, size_t entry, const std::function<void(const PlanStep&)>& animate);
    // Runs an interaction's action on Sim `sim` at once, whatever the Sim is
    // doing, to its end, as the game does those marked to run immediately:
    // they queue the real one, or need no Sim there (a light switched on).
    void run_immediately(uint16_t tree, int16_t sim, const VmObject& owner, std::vector<int16_t> args,
        const std::function<void(const PlanStep&)>& animate);
    // The same for the script named `name` in the object's group or its kind's; false if neither has one.
    bool run_named(int16_t id, const std::string& name);
    // A Sim has got up from a seat its script left it in: the end of the seat's
    // own "Stand": the Sim is standing, and the seat isn't in use.
    void got_up(int16_t sim, int16_t seat);
    // On Timer: trees objects have asked to be run after so many ticks
    // (again and again when looping), each on the object that asked.
    // run_timers counts them down and runs those due as entries are run
    // (run_entry), handing the animations they ask for to `animate`.
    struct Timer {
        int16_t owner = 0;
        uint16_t tree = 0;
        uint32_t private_group = 0, semi_group = 0;
        std::vector<int16_t> args;
        int ticks_left = 0, period = 0;
        bool looping = false;
    };
    std::vector<Timer> timers;
    void run_timers(int ticks, const std::function<void(int16_t owner, const PlanStep&)>& animate);
    // Objects' main scripts (their function table's second entry), each on
    // a thread of its own, as the game runs every object's: started for the
    // objects scripts make (a cleaning tracker counts the dirt down from its
    // main; without it a Sim scrubbed a sink for ever), then run on a tick at
    // a time. Animations they ask for go to `animate`, taken as played.
    void run_object_threads(int ticks, const std::function<void(int16_t owner, const PlanStep&)>& animate);
    std::map<int16_t, Thread> object_threads;
    std::vector<int16_t> pending_mains; // made since: their mains start next tick
    // Objects whose own script removed them (a flame that has burned out):
    // taken away once no script is running, as the script that asked runs on
    // to its end or its next wait first.
    std::vector<int16_t> removing_self;
    // Objects' animations playing with an events script, by the animated object.
    struct ObjectEvents {
        int16_t me = 0;           // whose script played it
        uint16_t tree = 0;
        uint32_t private_group = 0, semi_group = 0;
        int16_t stack_object = 0;
    };
    std::map<int16_t, ObjectEvents> object_events;
    void finish_removals();
    // Takes an object away if the engine will let it go. What's still in it
    // is taken away by finish_removals.
    void take_away(int16_t id);
    // Whether one of its kind lies on its tile, and it doesn't share it.
    bool is_place_taken(int16_t id) const;
    // Moves a Sim's needs on by their changes over `hours` of game time.
    static void advance_motives(VmObject& sim, double hours);
    // Object data 25: while above 0, Find Best Object For Function passes
    // the object over. It counts down one a tick.
    static constexpr size_t kLockoutCount = 25;
    static void count_down_lockouts(std::unordered_map<int16_t, VmObject>& objects, int ticks);
    // Person data 27, "tick counter": counts up one a tick. Scripts zero it
    // and read it back to do something every so often (a fire extinguisher
    // weakening the flames), or set it below 0 to wait.
    static constexpr size_t kTickCounter = 27;
    static void count_person_ticks(std::unordered_map<int16_t, VmObject>& objects, int ticks);

    // What the engine does for scripts (each optional).
    struct Place {
        float x = 0, y = 0; // in tiles
        int level = 0;
    };
    std::function<std::optional<Place>(int16_t id)> where;

    // Which whole multi-tile object a part belongs to (any number that is the
    // same for all its parts), if known. Else parts are told by their ids
    // being close and their standing together.
    std::function<std::optional<int16_t>(int16_t id)> whole_of;
    // The room an object or Sim is in (its object data 29, "room"), read
    // where it is now: the scripts compare rooms ("Route - Drop Location -
    // Same Room" looks for a spot in the Sim's room to drop a book on).
    std::function<std::optional<int16_t>(int16_t id)> room_of;
    // The neighborhood's Sims by neighbor id, in order (Set to Next walks
    // them: "neighbor id", "Verify Neighbor ID in Stack Object").
    std::vector<int16_t> neighbor_ids;
    // What the neighborhood keeps of one Sim's relationship with another, by
    // neighbor ids: number `var` of it (0 daily, 1 its state bits, 2
    // lifetime, 3 how they're family); 0 when there's none.
    std::function<std::optional<int16_t>(int16_t from, int16_t to, int var)> neighbor_relationship;
    // Sets one, making the relationship if there is none.
    std::function<void(int16_t from, int16_t to, int var, int16_t value)> set_neighbor_relationship;
    // How many community lots the neighborhood has (the phone offers a taxi
    // to them only if there are any).
    std::function<int()> community_lot_count;
    // The neighbourhood's lots by id, each with its zoning (0 homes, 1 community).
    std::function<std::vector<std::pair<int16_t, int16_t>>()> lot_zoning;
    // Generic Sims Call 40: a Sim (with the call's temp 0) is leaving the lot
    // for another; false if it can't.
    std::function<bool(int16_t sim, int16_t how)> lot_transition;
    // A neighborhood Sim, by neighbor id: entry `index` of its person data
    // (`person_data`), or else field `index` of what "neighbor in stack
    // object" tells (0 its object id on this lot, 1 whether it lives here,
    // 2 its age). Nothing when not known.
    std::function<std::optional<int16_t>(int16_t neighbor, int index, bool person_data)> neighbor_data;
    // A neighbor's GUID, and the GUID of the template it was made from (its
    // definition's fields 29 and 30: an NPC's, the shop clerk template).
    std::function<std::optional<std::pair<uint32_t, uint32_t>>(int16_t neighbor)> neighbor_guids;
    // The GUID of the whole of a multi-tile object, from one of its tiles.
    std::function<uint32_t(const VmObject&)> master_guid;
    // Value `index` of a room (as room_of numbers them), in the game's
    // order: 0 ambient light, 1 outside, 2 level, 3 area in tiles, 4 pool,
    // 5 windows. Nothing when not known.
    std::function<std::optional<int16_t>(int16_t room, int index)> room_value;
    // Makes an object of a GUID beside `near`; its id, or nothing.
    std::function<std::optional<int16_t>(uint32_t guid, int16_t near)> create_object;
    // A neighbor made a Sim on the lot (an NPC the game brings: a shop's
    // clerk), out of sight until it's placed: its object id.
    std::function<std::optional<int16_t>(int16_t neighbor)> create_neighbor;
    // Alter Budget: the family's money. `add` for income, else spent;
    // `test_only` asks whether it could be. False when there isn't enough
    // to spend; nullopt when the family's money isn't known.
    std::function<std::optional<bool>(int amount, bool add, bool test_only, int expense_type)> alter_budget;
    // The parts of a multi-tile object just made (by its master's id): made too, their ids.
    std::function<std::vector<int16_t>(int16_t master)> make_parts;
    // Moves an object to one of its own slots (as its model marks it), or tests whether it could.
    // 0 when it could (or can) be put there, else why not (4: off the lot).
    std::function<int(int16_t id, const BehaviorLibrary::RoutingSlot& slot, bool test_only)> snap_self;
    // Takes away an object a script made (others stay).
    std::function<void(int16_t id)> remove_object;
    // Puts an object somewhere for a script: false when it can't go there.
    enum class Put {
        Away,    // out of the world (kept, not shown)
        At,      // where `ref` is (on its tile, facing its way)
        InFront, // a tile in front of `ref`
        Held,    // in `ref`'s hand
        OnSlot,  // on `ref`'s first container slot (a counter's top)
        Near,    // the nearest free tile around `ref`
    };
    std::function<bool(int16_t id, Put how, int16_t ref)> place_object;
    // An animation laid over whatever a Sim does (Animate Overlay: how it
    // holds what it carries, breathing at the table), live only. A Sim has
    // several at once, the higher priority on top.
    struct SimOverlay {
        std::string animation;
        bool mirrored = false; // left for right: held in the other hand
        bool loop = false;     // else it plays once and is over
        int priority = 0;
    };
    std::function<void(int16_t sim, const SimOverlay& overlay)> overlay;
    // One of them (by its animation's name) or, with "", all of them stopped.
    std::function<void(int16_t sim, const std::string& animation)> stop_overlay;
    // Change Light: an object's light to `level`, 0 to 100, over so many ticks.
    std::function<void(int16_t object, int level, int ticks)> change_light;
    // Whether the game has an animation by this name (without "_anim").
    std::function<bool(const std::string& name)> animation_exists;
    // What a social's list means by "soc-hug-hugger" between Sims of two ages
    // ('a', 'c', ...): "a2c-soc-hug-hugger", or the nearest there is.
    static std::string social_animation(const std::string& name, char mine, char theirs, const std::function<bool(const std::string&)>& exists);
    // One that played once ran out: its events script hears so.
    void overlay_ran_out(int16_t sim, const std::string& animation);
    // An object's overlay (Animate Overlay on an object): its id and the animation's name.
    std::function<void(int16_t object, const std::string& animation)> object_overlay;
    // Effect Stop/Start (live only): an object's or Sim's effect started or
    // stopped, by name (its "Effects" list's), at a bone of it (its "Object
    // bones" list's, empty for its own place). An empty name stops all on it.
    // A bubble's picture is one of a strip, and it goes by itself after a while.
    struct EffectShow {
        int picture = -1; // which of the strip, -1 for the effect's own
        int ticks = 0;    // how long it shows, 0 until it's stopped
    };
    std::function<void(int16_t object, bool start, const std::string& effect, const std::string& bone, const EffectShow& show)> effect;
    // Play / Stop Sound Event (live only): a sound event started or stopped
    // by name (its "Sound ID Table" entry) on an object, by the one whose script it is.
    std::function<void(int16_t object, bool start, const std::string& sound, int16_t by)> sound;
    // Change Outfit (live only): a Sim puts on one of its outfits, by the
    // scripts' outfit number (0 everyday, 1 naked, 2 swimwear, 3 athletic,
    // ...), or the clothes of an outfit object (`uniform`, its GUID; 0 for
    // the Sim's own).
    std::function<void(int16_t sim, int16_t outfit, uint32_t uniform)> outfit;
    // Generic Sims Call 32: how many outfits a Sim has of a kind (the same
    // numbers); nothing when it isn't known.
    std::function<std::optional<int>(int16_t sim, int16_t outfit)> outfit_count;
    // Snaps an object into a container slot of another (a Sim's hand, a
    // fridge's shelf), after the scripts' own record of it has changed.
    std::function<void(int16_t id, int16_t container, int slot)> snap_object;
    // Change Material, live only: object `id` shows the material `material`
    // (by name) on its meshes of the group `part` (lowercase; empty for all).
    std::function<void(int16_t id, const std::string& material, const std::string& part)> change_material;
    // Snap, live only: moves the Sim `sim` to where the game would have it
    // for its next animation with `object` (its logical place, which the
    // animations are played from). `how` says where: one of the object's
    // routing slots (`slot`), into its first container slot, or in front of
    // it. False when the Sim can't be put there.
    enum class SnapTo { RoutingSlot, Contained, InFront };
    std::function<bool(int16_t sim, int16_t object, SnapTo how, const std::optional<BehaviorLibrary::RoutingSlot>& slot)> snap_sim;
    // Whether a Snap could put the Sim there (the spot not taken by an
    // object or behind a wall), without moving it: Snap's "test only".
    std::function<bool(int16_t sim, int16_t object, SnapTo how, const std::optional<BehaviorLibrary::RoutingSlot>& slot)> snap_free;
    // Snap Into for a Sim: into container slot `slot` of `object` (a seat),
    // keeping the way it faces. False when it can't.
    std::function<bool(int16_t sim, int16_t object, int slot)> snap_sim_into;
    // Whether the player answers the dialogs of the Sim `sim`'s scripts (one
    // of the family's, with the game's panels up): WaitKind::Food waits for
    // it. Without it they're answered at once.
    std::function<bool(int16_t sim)> asks_player;
    // Queues interaction `interaction` (its row in the object's interaction
    // table) of `object` for the Sim `sim` to do next; false if it can't.
    // (continuation: pushed by the Sim's own interaction at its priority,
    // which waits for it.)
    std::function<bool(int16_t sim, int16_t object, int interaction, bool continuation, const std::vector<int16_t>& args)> push_interaction;

    // Want Satisfy, live only: something a Sim wants or fears happened to the
    // Sim `owner` (an object id), about `subject` (an object id, or 0), with a
    // number; `mode` 0 counts it, the others only set the Sim's wants up.
    std::function<void(int16_t owner, uint32_t want, int16_t subject, int16_t value, uint8_t mode)> want_satisfy;

    // Dialog's text notifications ("TNS"), live only: a script puts one up
    // in the notification tray, changes its text, or takes it down. The text
    // is the script's own string, its tokens ($Me, $Local:0, ...) not yet
    // filled in; the values they name come with it.
    // Returns Show's id for the notification (the script keeps it in a temp), 0 if not shown.
    std::function<int(const Notification&)> notify;

    // Why the last run was Unknown.
    const std::string& unknown_reason() const { return m_reason; }
    const std::string& check_reason() const { return m_check_reason; } // the last check()'s

    // When set, told each step: script, node, opcode and result (for debugging).
    std::function<void(const std::string&)> trace;

    // When set, told each time a script needs what genie can't do yet: the
    // object running it, and the instruction as the game's own editor names
    // it with why ("Set to Next: obj with category == sp 0"), or a stand-in
    // ("(stand-in) Notify the Stack Object out of Idle"). The interaction
    // sweep ranks these.
    std::function<void(int16_t object, const std::string& gap)> on_gap;
    // The game's name for primitive `opcode` (its editor's list).
    std::string primitive_name(uint16_t opcode);

    // Simulator globals the scripts may read (time of day, ...), by index.
    std::unordered_map<int, int16_t> globals;

    // Relationships scripts have set, by A << 32 | B << 16 | which number.
    std::unordered_map<uint64_t, int16_t> relationships;

    // Every object on the lot, by id, smallest first: what "set to next" walks.
    std::vector<int16_t> object_ids;

    // Everything under way on the open lot: its objects' threads and timers,
    // their relationships and what's yet to be taken away. Taken when a lot
    // is left, for the next one to start with none of it (its objects have
    // the same ids), and put back when the lot is opened again.
    struct LotRun;
    LotRun take_lot_run();
    void put_lot_run(LotRun run);

private:
    int16_t m_main_starting = 0;         // the object whose main is taking its first step
    std::set<int16_t> m_posed_by_maker;  // new objects animated before their mains started
    std::vector<std::pair<int16_t, int16_t>> m_left_inside; // left in something taken away, and what that was
    enum class Mode { Check, Plan, Live };
    // What an instruction did: its result, or that it waits (live only) or
    // started another script (whose result comes back to it).
    enum class Step { True, False, Unknown, Wait, Pushed };
    // Runs the stack until it waits or empties; `resume` is the result of
    // the instruction it last waited at.
    Step execute(std::vector<Frame>& stack, VmObject& me, std::optional<Step> resume);
    // Whether an object's check for a function (a table's "can serve here")
    // lets `me` use it; a check that can't be worked out lets it.
    bool function_allowed(uint16_t check, const VmObject& object, VmObject& me);
    bool push(std::vector<Frame>& stack, uint16_t tree, uint32_t private_group, uint32_t semi_group, int16_t stack_object,
        std::vector<int16_t> args);
    Step call(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me);
    Step primitive(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me);
    std::optional<int16_t> get(uint8_t source, int16_t index, Frame& f, VmObject& me);
    bool set(uint8_t source, int16_t index, int16_t value, Frame& f, VmObject& me);
    Step unknown(std::string why);
    // A primitive genie stands in for rather than does (reported to on_gap).
    Step stand_in(uint16_t opcode, Step result);
    Step wait(Wait w);
    Step run_tree_by_name(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me);
    Step run_functional_tree(const BehaviorInstruction& ins, std::vector<Frame>& stack, const VmObject& me);
    Step find_best_object_for_function(const BehaviorInstruction& ins, Frame& f, VmObject& me);
    Step array_operation(const BehaviorInstruction& ins, Frame& f, VmObject& me);
    Step on_timer(const BehaviorInstruction& ins, Frame& f, VmObject& me);
    // Runs `tree` on object `id` to its end on a scratch thread (run_entry).
    void run_scratch(int16_t id, uint16_t tree, uint32_t private_group, uint32_t semi_group, std::vector<int16_t> args,
        const std::function<void(const PlanStep&)>& animate, int16_t stack_object = 0);
    Step animate(const BehaviorInstruction& ins, Frame& f, VmObject& me, bool sim);
    // Shows what was hidden until taken, and what it holds.
    void uncover(int16_t id);
    // Reach/Put's take (an object into my hand) or put (what I hold into a slot of one).
    bool reach(VmObject& me, int16_t target, bool put, int slot);
    // Runs what `taken`, just taken into my hand, says of how to hold it
    // ("CT - Set Carry") on top of the stack; false if it has nothing.
    bool push_carry(std::vector<Frame>& stack, int16_t taken);
    // Whether the game has what an age's list names: some name a child's
    // ("o2c-cake-carry") that was never made, and the adults' is played.
    bool there(const std::string& name) const;
    std::vector<uint32_t> list_groups(uint8_t where, const Frame& f) const;
    const VmObject* other_sim(const VmObject& sim, Frame& f, VmObject& me);
    // The animation a text list names for a Sim, and the group it's in.
    std::pair<std::string, uint32_t> sim_animation_entry(uint16_t table, uint16_t index, uint8_t where, const Frame& f,
        const VmObject& sim, const VmObject* with);
    std::optional<PlanStep> animation_names(const BehaviorInstruction& ins, Frame& f, VmObject& me, bool sim, bool& failed);
    std::optional<float> distance(int16_t a, int16_t b, int& levels);

    BehaviorLibrary& m_library;
    ObjectLookup m_objects;
    std::string m_reason, m_check_reason;
    std::string m_last_reason; // the latest unknown's, for on_gap
    int16_t m_running = 0;     // the object whose script runs
    size_t m_steps = 0;
    uint32_t m_random = 0x2545F491;
    std::unordered_map<int, int16_t> m_advert; // what check scripts set for autonomy
    Mode m_mode = Mode::Check;
    Thread* m_thread = nullptr; // live: the thread running
    // A Sim's overlay that names a script for its events (Animate Overlay,
    // operands 4-5): stopped, the script hears it ended, as the game tells
    // it (the diary's writing overlay puts the pen away then).
    struct OverlayEvents {
        uint16_t animation = 0, table = 0, tree = 0;
        std::string name;
        uint32_t private_group = 0, semi_group = 0;
        int16_t stack_object = 0;
    };
    std::unordered_map<int16_t, std::vector<OverlayEvents>> m_overlay_events; // by Sim
    std::unordered_map<int16_t, int16_t> m_main_args; // what the script that made an object gave its main to start with
    // Inventories of tokens (Manage Inventory): the lot's, the neighborhood's,
    // a Sim's (what she has cooked, the fridge's food). Each token has a
    // GUID and numbered properties. Kept while the lot is open.
    struct InventoryToken {
        uint32_t guid = 0;
        std::vector<int16_t> properties; // property 1 first
        // The object put away as the token, when there was one (a shop's
        // basket, put away as the family's shopping): its GUID and
        // attributes, for it to be made again.
        uint32_t object_guid = 0;
        std::vector<int16_t> object_attributes;
    };
    std::map<std::pair<int, int>, std::vector<InventoryToken>> m_inventories;
    // The token a script took out to read or change ("temp token"), by object.
    struct TempToken {
        InventoryToken token;
        std::pair<int, int> inventory{};
        int index = 0; // 1 first
    };
    std::unordered_map<int16_t, TempToken> m_temp_tokens;
    Step manage_inventory(const BehaviorInstruction& ins, Frame& f, VmObject& me);
    void end_overlay(VmObject& sim, const OverlayEvents& o, bool stopped);
    void overlay_event(VmObject& sim, const OverlayEvents& o, int16_t event, bool stopped);
    // A function's entry in an object's function table, from the number scripts use.
    static size_t function_entry(uint16_t function);
    // Planning (see plan()).
    Plan* m_plan = nullptr;
    AnimationNames m_names;
    size_t m_plan_limit = 0;
    bool m_stop = false;
};

struct SimAntics::LotRun {
    std::vector<int16_t> object_ids;
    std::unordered_map<uint64_t, int16_t> relationships;
    std::vector<Timer> timers;
    std::map<int16_t, Thread> object_threads;
    std::vector<int16_t> pending_mains, removing_self;
    std::map<int16_t, ObjectEvents> object_events;
    std::set<int16_t> posed_by_maker;
    std::vector<std::pair<int16_t, int16_t>> left_inside;
    std::unordered_map<int16_t, std::vector<OverlayEvents>> overlay_events;
    std::unordered_map<int16_t, TempToken> temp_tokens;
};

} // namespace genie
