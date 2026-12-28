#include "content/simantics.h"

#include "content/hash.h"
#include "content/string_table.h"

#include <algorithm>
#include <cmath>
#include <cctype>

#include <cstdlib>
#include <cstring>
#include <format>
#include <tuple>

namespace genie {
namespace {

uint64_t key_of(uint32_t group, uint16_t id) { return static_cast<uint64_t>(group) << 16 | id; }

// Where a script or constants id lives: below 0x1000 the global scripts,
// then the object's own, then its shared ones.
uint32_t group_for(uint16_t id, uint32_t private_group, uint32_t semi_group)
{
    return id < 0x1000 ? group_ids::GlobalBehavior : id < 0x2000 ? private_group : semi_group;
}

// A Sim's age (person data 58): 1 baby, 2 toddler, 3 child, 16 teen, 19
// adult, 51 elder.
int16_t sim_age(const VmObject& sim) { return sim.person_data.size() > 58 ? sim.person_data[58] : 19; }

// The letter its animations start with ("t2o-swingSet-getIn").
char age_letter(const VmObject& sim)
{
    switch (sim_age(sim)) {
    case 1: return 'b';
    case 2: return 'p';
    case 3: return 'c';
    case 16: return 't';
    case 51: return 'e';
    default: return 'a';
    }
}

// The text list with its animations, and the one with what objects do with
// a Sim of its age. The adults' (0x81, 0x86) have everything, the others
// what differs, at the same places. 0x80 stands for the global adults' list.
constexpr uint16_t kAdultAnimations = 0x81, kSocialAnimations = 0x83, kObjectAnimations = 0x86, kGlobalAnimations = 0x80;
uint16_t sim_text_table(const VmObject& sim)
{
    switch (age_letter(sim)) {
    case 'b': return 0x91;
    case 'p': return 0x89;
    case 'c': return 0x82;
    case 't': return 0x8A;
    case 'e': return 0x8B;
    default: return kAdultAnimations;
    }
}
uint16_t object_text_table(char age)
{
    switch (age) {
    case 'p': return 0x193;
    case 'c': return 0x192;
    case 't': return 0x191;
    case 'e': return 0x190;
    default: return kObjectAnimations;
    }
}

// Whether a list's entry is an animation's name ("a2o-chair-getIn",
// "t-idle"): lists also hold blanks, ".", "*" and notes for places the
// adults' list is meant to fill.
bool names_animation(std::string_view s)
{
    const auto letter = [&](size_t i) { return i < s.size() && std::isalpha(static_cast<unsigned char>(s[i])); };
    if (!letter(0)) return false;
    const size_t dash = s.size() > 1 && s[1] == '2' && letter(2) ? 3 : 1;
    return s.size() > dash + 1 && s[dash] == '-';
}

// Where an expression reads or writes. The numbering is the game's.
namespace source {
constexpr uint8_t MyAttribute = 0, StackAttribute = 1, MySemiAttribute = 2, MyData = 3, StackData = 4,
                  StackSemiAttribute = 5, Global = 6, Literal = 7, Temp = 8, Param = 9, StackObjectId = 10,
                  TempByTemp = 11, StackTemp = 13, CheckTreeAdRange = 12, MyMotive = 14, StackMotive = 15, StackMotiveByTemp = 17, MyPersonData = 18, StackPersonData = 19, StackDefinition = 21,
                  StackAttributeByParam = 22, Local = 25, Constant = 26, CheckTreeAdPersonality = 28, CheckTreeAdMin = 29, MyPersonDataByTemp = 30,
                  StackPersonDataByTemp = 31, StackSemiAttributeByParam = 50, StackSlot = 16, MySlot = 20, MySlotByTemp = 48,
                  MyArrayIterator = 41, StackArrayIterator = 42, MyArrayIteratorData = 43, StackArrayIteratorData = 44,
                  MyArrayAtTemp = 45, StackArrayAtTemp = 46, NeighborInStack = 24, NeighborPersonData = 32, RoomByTemp0 = 23;
} // namespace source

const char* source_name(uint8_t s)
{
    static const char* kNames[] = {"my attribute", "stack object attribute", "my semi-attribute", "my object data",
        "stack object data", "stack object semi-attribute", "global", "literal", "temp", "param", "stack object id",
        "temp[temp]", "check tree ad range", "stack object temp", "my motive", "stack object motive", "stack object slot",
        "stack object motive[temp]", "my person data", "stack object person data", "my slot", "stack object definition",
        "stack object attribute[param]", "room[temp0]", "neighbor in stack object", "local", "constant", "unused",
        "check tree ad personality", "check tree ad min", "my person data[temp]", "stack object person data[temp]",
        "neighbor's person data", "job data", "neighborhood data", "stack object function", "my type attribute",
        "stack object type attribute", "neighbor's definition", "my temp token", "stack object temp token",
        "my object array iterator index", "stack object's object array iterator index", "my object array iterator data",
        "stack object's object array iterator data", "my object array element at temp", "stack object's object array element at temp",
        "constants[temp]", "my slot[temp]", "stack object's slot[temp]", "stack object semi-attribute[param]",
        "stack object's master definition"};
    return s < std::size(kNames) ? kNames[s] : "a data source";
}

// An object's array `n` (made as scripts first use it; the game sizes
// them by its definition's "number of object arrays"), and its iterator.
constexpr int kMaxArrays = 64;
std::vector<int16_t>* object_array(VmObject& o, int n)
{
    if (n < 0 || n >= kMaxArrays) return nullptr;
    if (static_cast<size_t>(n) >= o.arrays.size()) o.arrays.resize(static_cast<size_t>(n) + 1);
    return &o.arrays[static_cast<size_t>(n)];
}
int16_t* array_iterator(VmObject& o, int n)
{
    if (n < 0 || n >= kMaxArrays) return nullptr;
    if (static_cast<size_t>(n) >= o.array_iterators.size()) o.array_iterators.resize(static_cast<size_t>(n) + 1, 0);
    return &o.array_iterators[static_cast<size_t>(n)];
}

template <typename T>
std::optional<int16_t> at(const T& values, int index)
{
    if (index < 0 || static_cast<size_t>(index) >= values.size()) return std::nullopt;
    return static_cast<int16_t>(values[static_cast<size_t>(index)]);
}

template <typename T>
bool put(T& values, int index, int16_t v)
{
    if (index < 0 || static_cast<size_t>(index) >= values.size()) return false;
    values[static_cast<size_t>(index)] = v;
    return true;
}

// Semi-attributes: an object keeps as many as its scripts have used, and
// many are saved with none (the beds of the shipped lots), though their
// scripts still read them. One it doesn't have reads as 0 (taken to be the
// game's way, as those checks run there without error), and writing one
// makes room for it.
constexpr int kMaxSemiAttributes = 256;
std::optional<int16_t> semi_at(const std::vector<int16_t>& values, int index)
{
    if (index < 0 || index >= kMaxSemiAttributes) return std::nullopt;
    return static_cast<size_t>(index) < values.size() ? values[static_cast<size_t>(index)] : int16_t{0};
}
bool semi_put(std::vector<int16_t>& values, int index, int16_t v)
{
    if (index < 0 || index >= kMaxSemiAttributes) return false;
    if (static_cast<size_t>(index) >= values.size()) values.resize(static_cast<size_t>(index) + 1, 0);
    values[static_cast<size_t>(index)] = v;
    return true;
}

constexpr size_t kMaxSteps = 200000;
constexpr int kMaxDepth = 64;

} // namespace

// Go To Routing Slot's slot from a local or a parameter, the Sim to end up
// right on its spot: genie's own, for house_rules (the game's scripts have it
// as a parameter's, a literal or a global slot, and near enough will do).
constexpr uint16_t kLocalSlot = 0x7F00, kParamSlot = 0x7F01;

// Where genie departs from the game's scripts on purpose, the script and
// instruction changed by number.
void BehaviorLibrary::house_rules(uint32_t group, uint16_t id, Behavior& b)
{
    auto branch = [&](size_t at, uint16_t opcode, std::optional<uint16_t> on_true, std::optional<uint16_t> on_false) {
        if (at >= b.code.size() || b.code[at].opcode != opcode) return; // not the script these were written for
        if (on_true) b.code[at].on_true = *on_true;
        if (on_false) b.code[at].on_false = *on_false;
    };
    constexpr uint32_t kEspressoCup = 0x7F978FF9;
    if (group == kEspressoCup && id == 0x1000) {
        // Function - Init: the step that lets the cup stand on counters
        // (height flag 4) is skipped over in the game; taken here, a Sim
        // puts a finished cup down on the kitchen counter by her rather
        // than carrying it to the nearest end table, even upstairs.
        branch(3, 0x0002, 4, std::nullopt);
        branch(4, 0x0002, 7, std::nullopt);
    }
    if (group == kEspressoCup && id == 0x1008) {
        // Sub - Put Cup Down: the game passes over dining tables (category
        // 35) when it looks for a surface; here they count like any table.
        branch(17, 0x0002, 3, 3);
    }
    // Serving a table: the game's Sim stands at one spot of it and puts every
    // plate down from there. Here it goes to each place to put its plate
    // down (the table's routing slots 1 to 4: north, east, south and west, as
    // the places are numbered), or stands as in the game where it can't.
    constexpr uint32_t kTables = 0x7F7234D0;
    auto walk_to_place = [&](size_t at, uint16_t data, uint16_t scope) {
        if (at >= b.code.size() || b.code[at].opcode != 0x002D) return;
        const auto as_in_game = b.code[at];
        auto& go = b.code[at];
        go.operands[0] = static_cast<uint8_t>(data);
        go.operands[1] = static_cast<uint8_t>(data >> 8);
        go.operands[2] = static_cast<uint8_t>(scope);
        go.operands[3] = static_cast<uint8_t>(scope >> 8);
        go.on_false = static_cast<uint16_t>(b.code.size());
        b.code.push_back(as_in_game);
    };
    if (group == kTables && id == 0x2008) walk_to_place(6, 1, kLocalSlot); // Function - Serving Surface: the place in local 1
    if (group == kTables && id == 0x2018) walk_to_place(1, 0, kParamSlot); // CT - Serve - Serve to Slot Num: in parameter 0
}

const Behavior* BehaviorLibrary::behavior(uint32_t group, uint16_t id)
{
    const uint64_t k = key_of(group, id);
    if (auto it = m_behaviors.find(k); it != m_behaviors.end()) return it->second ? &*it->second : nullptr;
    std::optional<Behavior> b;
    std::string error;
    if (auto d = m_resources.read({type_ids::Behavior, group, id, 0}, error)) b = Behavior::parse(*d, error);
    if (b) house_rules(group, id, *b);
    auto& slot = m_behaviors[k];
    slot = std::move(b);
    return slot ? &*slot : nullptr;
}

const BehaviorConstants* BehaviorLibrary::constants(uint32_t group, uint16_t id)
{
    const uint64_t k = key_of(group, id);
    if (auto it = m_constants.find(k); it != m_constants.end()) return it->second ? &*it->second : nullptr;
    std::optional<BehaviorConstants> c;
    std::string error;
    if (auto d = m_resources.read({type_ids::BehaviorConstants, group, id, 0}, error)) c = BehaviorConstants::parse(*d, error);
    auto& slot = m_constants[k];
    slot = std::move(c);
    return slot ? &*slot : nullptr;
}

uint32_t BehaviorLibrary::semi_global_group(uint32_t group)
{
    if (auto it = m_semi_globals.find(group); it != m_semi_globals.end()) return it->second;
    uint32_t out = 0;
    // A GLOB: a 64-byte name, then the shared scripts' name, length first;
    // their group is that name's hash.
    std::string error;
    if (auto d = m_resources.read({0x474C4F42, group, 1, 0}, error); d && d->size() > 65 && d->size() >= 65u + (*d)[64]) {
        out = group_hash(std::string(reinterpret_cast<const char*>(d->data()) + 65, (*d)[64]));
    }
    m_semi_globals[group] = out;
    return out;
}

uint16_t BehaviorLibrary::find_by_name(uint32_t group, const std::string& name)
{
    if (m_ids_by_group.empty()) {
        for (const ResourceKey& k : m_resources.keys_of_type(type_ids::Behavior)) {
            m_ids_by_group[k.group].push_back(static_cast<uint16_t>(k.instance));
        }
    }
    auto it = m_ids_by_group.find(group);
    if (it == m_ids_by_group.end()) return 0;
    for (uint16_t id : it->second) {
        if (const Behavior* b = behavior(group, id); b && b->name == name) return id;
    }
    return 0;
}

const std::vector<std::pair<uint16_t, uint16_t>>& BehaviorLibrary::functions(uint32_t group, uint32_t instance)
{
    const uint64_t k = static_cast<uint64_t>(group) << 32 | instance;
    if (auto it = m_functions.find(k); it != m_functions.end()) return it->second;
    std::vector<std::pair<uint16_t, uint16_t>> out;
    // An OBJf: a 64-byte name, 8 bytes, "fJBO", a count, then a check and an
    // action script id for each function.
    std::string error;
    auto d = m_resources.read({0x4F424A66, group, instance, 0}, error);
    if (!d) {
        // Objects of one group mostly share one table.
        for (const ResourceKey& key : m_resources.keys_of_type(0x4F424A66)) {
            if (key.group == group && (d = m_resources.read(key, error))) break;
        }
    }
    if (d && d->size() >= 80 && std::memcmp(d->data() + 72, "fJBO", 4) == 0) {
        uint32_t count = 0;
        std::memcpy(&count, d->data() + 76, 4);
        for (size_t i = 0; i < count && 80 + i * 4 + 4 <= d->size(); ++i) {
            uint16_t guard = 0, action = 0;
            std::memcpy(&guard, d->data() + 80 + i * 4, 2);
            std::memcpy(&action, d->data() + 82 + i * 4, 2);
            out.emplace_back(guard, action);
        }
    }
    return m_functions[k] = std::move(out);
}

const std::vector<BehaviorLibrary::RoutingSlot>& BehaviorLibrary::slots(uint32_t group, uint32_t instance, uint16_t wanted)
{
    const uint64_t k = static_cast<uint64_t>(group) << 32 | (instance & 0xFFFF) << 16 | wanted;
    if (auto it = m_slots.find(k); it != m_slots.end()) return it->second;
    std::vector<RoutingSlot> out;
    // A SLOT: a 64-byte name, "TOLS", a version, 4 bytes, a count, then
    // 78-byte entries (TS2's; older files are laid out otherwise and left
    // out): type, offset, then standing/sitting/ground, flags, snap target,
    // proximities, ..., facing.
    std::string error;
    auto d = m_resources.read({0x534C4F54, group, instance, 0}, error);
    if (d && d->size() >= 80 && std::memcmp(d->data() + 64, "TOLS", 4) == 0) {
        uint32_t version = 0, count = 0;
        std::memcpy(&version, d->data() + 68, 4);
        std::memcpy(&count, d->data() + 76, 4);
        constexpr size_t kEntry = 78;
        if (version >= 67 && count && d->size() >= 80 + count * kEntry) {
            for (size_t i = 0; i < count; ++i) {
                const uint8_t* q = d->data() + 80 + i * kEntry;
                uint16_t type = 0;
                std::memcpy(&type, q, 2);
                if (type != wanted) continue;
                RoutingSlot r;
                std::memcpy(&r.x, q + 2, 4);
                std::memcpy(&r.y, q + 6, 4);
                std::memcpy(&r.z, q + 10, 4);
                std::memcpy(&r.flags, q + 26, 4);
                std::memcpy(&r.snap_target, q + 30, 4);
                std::memcpy(&r.min_proximity, q + 34, 4);
                std::memcpy(&r.max_proximity, q + 38, 4);
                std::memcpy(&r.optimal_proximity, q + 42, 4);
                int32_t facing = 0;
                std::memcpy(&facing, q + 62, 4);
                r.facing = facing;
                // Its bone, by index into the model's bone names (a list of
                // several where any will do).
                int32_t bone = -1;
                std::memcpy(&bone, q + 70, 4);
                if (bone >= 0) {
                    const std::string names = text(group, 0x90, static_cast<uint16_t>(bone));
                    size_t at = 0;
                    while (at < names.size()) {
                        size_t end = names.find(',', at);
                        if (end == std::string::npos) end = names.size();
                        std::string one = names.substr(at, end - at);
                        one.erase(0, one.find_first_not_of(' '));
                        while (!one.empty() && one.back() == ' ') one.pop_back();
                        for (char& c : one) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        if (!one.empty()) r.bones.push_back(std::move(one));
                        at = end + 1;
                    }
                }
                out.push_back(r);
            }
        }
    }
    return m_slots[k] = std::move(out);
}

std::string BehaviorLibrary::text(uint32_t group, uint16_t table, uint16_t index)
{
    const uint64_t k = static_cast<uint64_t>(group) << 16 | table;
    auto it = m_texts.find(k);
    if (it == m_texts.end()) {
        std::vector<std::string> all;
        std::string error;
        if (auto d = m_resources.read({0x53545223, group, table, 0}, error)) {
            if (auto t = StringTable::parse(*d, error)) {
                for (size_t i = 0; i < 2048; ++i) {
                    auto v = t->get(i);
                    if (!v) break;
                    all.push_back(std::move(*v));
                }
            }
        }
        it = m_texts.emplace(k, std::move(all)).first;
    }
    return index < it->second.size() ? it->second[index] : std::string{};
}

SimAntics::Step SimAntics::unknown(std::string why)
{
    m_last_reason = why;
    if (m_reason.empty()) m_reason = std::move(why);
    return Step::Unknown;
}

std::string SimAntics::primitive_name(uint16_t opcode)
{
    // The game ships its editor's names (STR# 0x8B in the behaviour
    // strings group).
    constexpr uint32_t kEditorStrings = 0x7FE59FD0;
    std::string name = m_library.text(kEditorStrings, 0x8B, opcode);
    return name.empty() ? std::format("primitive 0x{:02X}", opcode) : name;
}

SimAntics::Step SimAntics::stand_in(uint16_t opcode, Step result)
{
    if (on_gap) on_gap(m_running, "(stand-in) " + primitive_name(opcode));
    return result;
}

SimAntics::Step SimAntics::wait(Wait w)
{
    // Checks can't wait; plans take the wait as over at once.
    if (m_mode == Mode::Check) return unknown("it would wait");
    if (m_mode == Mode::Plan) return Step::True;
    m_thread->wait = std::move(w);
    return Step::Wait;
}

SimAntics::Result SimAntics::run(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, std::span<const int16_t> args)
{
    m_reason.clear();
    m_steps = 0;
    m_advert.clear();
    action_strings.clear();
    if (m_mode != Mode::Plan) m_mode = Mode::Check;
    std::vector<Frame> stack;
    if (!push(stack, tree, owner.private_group, owner.semi_group, stack_object, std::vector<int16_t>(args.begin(), args.end()))) {
        unknown(std::format("script 0x{:04X} not found", tree));
        return Result::Unknown;
    }
    const Step s = execute(stack, me, std::nullopt);
    return s == Step::True ? Result::True : s == Step::False ? Result::False : Result::Unknown;
}

SimAntics::Result SimAntics::check(uint32_t group, uint16_t tree, VmObject me, std::span<const int16_t> args)
{
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    const size_t outer_steps = m_steps;
    const std::string outer_reason = m_reason;
    const auto outer_advert = m_advert;
    const auto outer_strings = action_strings;
    VmObject owner;
    owner.private_group = owner.semi_group = group;
    m_thread = nullptr;
    m_mode = Mode::Check;
    const Result r = run(tree, me, owner, 0, args);
    m_check_reason = m_reason;
    m_thread = outer;
    m_mode = outer_mode;
    m_steps = outer_steps;
    m_reason = outer_reason;
    m_advert = outer_advert;
    action_strings = outer_strings;
    return r;
}

SimAntics::Plan SimAntics::plan(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, AnimationNames names,
    size_t max_steps)
{
    Plan out;
    m_plan = &out;
    m_names = std::move(names);
    m_plan_limit = max_steps;
    m_stop = false;
    m_mode = Mode::Plan;
    const Result r = run(tree, me, owner, stack_object);
    m_mode = Mode::Check;
    out.complete = !m_stop && r != Result::Unknown;
    if (!out.complete) out.stopped = m_reason.empty() ? "cut off" : m_reason;
    m_plan = nullptr;
    m_names = nullptr;
    m_stop = false;
    return out;
}

SimAntics::Thread SimAntics::start(uint16_t tree, VmObject& me, const VmObject& owner, int16_t stack_object, std::span<const int16_t> args)
{
    Thread t;
    t.me = me.id;
    if (!push(t.stack, tree, owner.private_group, owner.semi_group, stack_object, std::vector<int16_t>(args.begin(), args.end()))) {
        t.done = true;
        t.error = std::format("script 0x{:04X} not found", tree);
        return t;
    }
    m_steps = 0;
    m_reason.clear();
    m_mode = Mode::Live;
    m_thread = &t;
    const Step s = execute(t.stack, me, std::nullopt);
    m_thread = nullptr;
    m_mode = Mode::Check;
    if (s != Step::Wait) {
        t.done = true;
        t.result = s == Step::True;
        if (s == Step::Unknown) t.error = m_reason;
    }
    return t;
}

void SimAntics::finish_wait(Thread& t, bool result)
{
    if (t.done) return;
    VmObject* me = m_objects(t.me);
    if (!me || t.stack.empty()) {
        t.done = true;
        t.error = "the Sim is gone";
        return;
    }
    finish_reach(t);
    const bool rerun = t.wait.rerun;
    const int16_t taken = std::exchange(t.taken, int16_t{0});
    t.wait = {};
    m_steps = 0;
    m_reason.clear();
    m_mode = Mode::Live;
    m_thread = &t;
    // A reach that took something into the hand: how it's held first.
    const bool carry = taken && result && !rerun && push_carry(t.stack, taken);
    const Step s = execute(t.stack, *me, rerun || carry ? std::nullopt : std::optional<Step>(result ? Step::True : Step::False));
    m_thread = nullptr;
    m_mode = Mode::Check;
    if (s != Step::Wait) {
        t.done = true;
        t.result = s == Step::True;
        if (s == Step::Unknown) t.error = m_reason;
    }
}

void SimAntics::finish_reach(Thread& t)
{
    if (!t.wait.reach_pending) return;
    t.wait.reach_pending = false;
    VmObject* me = m_objects(t.me);
    if (!me) return;
    const Mode outer = m_mode;
    m_mode = Mode::Live;
    if (reach(*me, t.wait.reach_target, t.wait.reach_put, t.wait.reach_slot) && !t.wait.reach_put && me->person) t.taken = t.wait.reach_target;
    m_mode = outer;
}

bool SimAntics::push_carry(std::vector<Frame>& stack, int16_t taken)
{
    // Taken into the hand: the Sim holds it as the object says, its
    // "CT - Set Carry" (a plate flat on the palm), which no script calls:
    // without it a dirty plate went to the sink hanging on edge.
    const VmObject* o = m_objects(taken);
    if (!o || stack.size() > static_cast<size_t>(kMaxDepth)) return false;
    uint16_t carry = 0;
    for (uint32_t g : {o->private_group, o->semi_group}) {
        if (g && (carry = m_library.find_by_name(g, "CT - Set Carry"))) break;
    }
    if (!carry || !push(stack, carry, o->private_group, o->semi_group, taken, {})) return false;
    stack.back().returns_true = true; // the reach itself succeeded
    return true;
}

void SimAntics::uncover(int16_t id)
{
    // A meal's dishes and food are made hidden (Hidden Flags, 1) until they
    // are taken: "CT - Grab" shows those served, and taking one shows the
    // Sim's own helping. Left hidden, its bowl was cleaned up like a meal
    // without a dish: into the trash instead of the sink.
    constexpr size_t kHiddenFlags = 34;
    for (int depth = 0; id && depth < 8; ++depth) {
        VmObject* o = m_objects(id);
        if (!o || o->person) return;
        if (o->data.size() > kHiddenFlags) o->data[kHiddenFlags] &= ~1;
        id = at(o->slot_contents, 0).value_or(int16_t{0});
    }
}

bool SimAntics::reach(VmObject& me, int16_t target, bool put, int slot)
{
    // A Sim's hands are its slots 0 and 1. Something taken with one hand
    // full goes in the other: taking a chess piece, the Sim holds the one it
    // moves and takes the one it captures, puts the first down on the
    // square and the script then takes the captured one away. (It went in
    // the same hand, so the moving piece was dropped, never seen again, and
    // the captured one put back on its square.)
    const int16_t first = at(me.slot_contents, 0).value_or(int16_t{0});
    if (!put) {
        const VmObject* o = m_objects(target);
        if (!o || o->person) return false;
        const int hand = first && first != target && !at(me.slot_contents, 1).value_or(int16_t{0}) ? 1 : 0;
        contain(target, me.id, hand);
        if (snap_object) snap_object(target, me.id, hand);
        uncover(target);
        return true;
    }
    const int16_t held = first ? first : at(me.slot_contents, 1).value_or(int16_t{0});
    if (!held) return false;
    contain(held, target, slot);
    if (snap_object) snap_object(held, target, slot);
    return true;
}

std::vector<SimAntics::PlanStep> SimAntics::run_event(Thread& t, int16_t event)
{
    std::vector<PlanStep> out;
    if (t.done || t.stack.empty() || t.wait.kind != WaitKind::Animate || !t.wait.event_tree) return out;
    VmObject* me = m_objects(t.me);
    if (!me) return out;
    const Frame& at = t.stack.back();
    std::vector<Frame> stack;
    // Its parameters: the event's number, then the object the Sim animates
    // with (the stack object then), which a script that makes something in
    // its event (a lighter) takes back as its stack object after.
    if (!push(stack, t.wait.event_tree, at.private_group, at.semi_group, at.stack_object, {event, at.stack_object})) return out;
    // Its own scratch thread: what it waits for (an object's animation) is
    // taken as done at once, and the Sim's own wait is left as it was.
    Thread scratch;
    scratch.me = t.me;
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    m_thread = &scratch;
    m_mode = Mode::Live;
    m_reason.clear();
    std::optional<Step> resume;
    for (int waits = 0; waits < 16; ++waits) {
        m_steps = 0;
        const Step s = execute(stack, *me, resume);
        if (s != Step::Wait) break;
        if (scratch.wait.kind == WaitKind::Animate && !scratch.wait.animation.object_animation.empty()) out.push_back(scratch.wait.animation);
        const bool rerun = scratch.wait.rerun;
        scratch.wait = {};
        resume = rerun ? std::nullopt : std::optional<Step>(Step::True);
        if (rerun) break; // waiting for something to change: not in an event
    }
    m_thread = outer;
    m_mode = outer_mode;
    t.assumed += scratch.assumed;
    return out;
}

std::vector<SimAntics::PlanStep> SimAntics::object_animation_ended(int16_t object)
{
    std::vector<PlanStep> out;
    const auto it = object_events.find(object);
    if (it == object_events.end() || m_thread) return out;
    const ObjectEvents e = it->second;
    object_events.erase(it);
    VmObject* me = m_objects(e.me);
    if (!me || !m_objects(object)) return out;
    std::vector<Frame> stack;
    if (!push(stack, e.tree, e.private_group, e.semi_group, e.stack_object, {9999, e.stack_object})) return out;
    Thread scratch;
    scratch.me = e.me;
    m_thread = &scratch;
    m_mode = Mode::Live;
    m_reason.clear();
    std::optional<Step> resume;
    for (int waits = 0; waits < 16; ++waits) {
        m_steps = 0;
        const Step s = execute(stack, *me, resume);
        if (s != Step::Wait) break;
        if (scratch.wait.kind == WaitKind::Animate && !scratch.wait.animation.object_animation.empty()) out.push_back(scratch.wait.animation);
        const bool rerun = scratch.wait.rerun;
        scratch.wait = {};
        resume = rerun ? std::nullopt : std::optional<Step>(Step::True);
        if (rerun) break;
    }
    m_thread = nullptr;
    return out;
}

void SimAntics::overlay_ran_out(int16_t sim, const std::string& animation)
{
    const auto it = m_overlay_events.find(sim);
    VmObject* o = m_objects(sim);
    if (it == m_overlay_events.end() || !o) return;
    auto& events = it->second;
    const auto e = std::find_if(events.begin(), events.end(), [&](const OverlayEvents& x) {
        // (The name may come back in small letters, and be one of an entry's several.)
        return std::ranges::search(x.name, animation, [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        }).begin() != x.name.end();
    });
    if (e == events.end()) return;
    const OverlayEvents ended = *e;
    events.erase(e);
    end_overlay(*o, ended, false);
}

void SimAntics::end_overlay(VmObject& sim, const OverlayEvents& o, bool stopped)
{
    // The overlay's script hears event 9997, that it's giving way (where
    // idles, dances and mimes start their next), and then 9999, "ended" (the
    // global constants' 0x124 #0 and #2). The fifth parameter is 1 when it
    // was stopped rather than run out: they start another only when it's 0.
    // Run at once, on a scratch thread, as the animations' own events are.
    for (const int16_t event : {int16_t{9997}, int16_t{9999}}) overlay_event(sim, o, event, stopped);
}

void SimAntics::overlay_event(VmObject& sim, const OverlayEvents& o, int16_t event, bool stopped)
{
    if (!m_objects(o.stack_object)) return; // (gone since: another lot)
    std::vector<Frame> stack;
    if (!push(stack, o.tree, o.private_group, o.semi_group, o.stack_object, {event, 0, 0, 0, static_cast<int16_t>(stopped ? 1 : 0)})) return;
    Thread scratch;
    scratch.me = sim.id;
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    const size_t outer_steps = m_steps;
    const std::string outer_reason = m_reason;
    m_thread = &scratch;
    m_mode = Mode::Live;
    m_steps = 0;
    m_reason.clear();
    std::optional<Step> resume;
    for (int waits = 0; waits < 16; ++waits) {
        const Step s = execute(stack, sim, resume);
        if (s != Step::Wait || scratch.wait.rerun) break;
        scratch.wait = {};
        resume = Step::True;
    }
    m_thread = outer;
    m_mode = outer_mode;
    m_steps = outer_steps;
    m_reason = outer_reason;
}

std::vector<std::pair<uint32_t, std::vector<int16_t>>> SimAntics::take_objects(int whose, int owner, uint32_t token_guid)
{
    std::vector<std::pair<uint32_t, std::vector<int16_t>>> out;
    const auto it = m_inventories.find({whose, owner});
    if (it == m_inventories.end()) return out;
    std::erase_if(it->second, [&](const InventoryToken& t) {
        if (t.guid != token_guid || !t.object_guid) return false;
        out.emplace_back(t.object_guid, t.object_attributes);
        return true;
    });
    return out;
}

std::optional<int16_t> SimAntics::make_in_hand(uint32_t guid, int16_t sim)
{
    const auto id = create_object ? create_object(guid, sim) : std::nullopt;
    if (!id) return std::nullopt;
    object_ids.insert(std::upper_bound(object_ids.begin(), object_ids.end(), *id), *id);
    contain(*id, sim, 0);
    if (place_object) place_object(*id, Put::Held, sim);
    run_init(*id);
    if (m_objects(*id)) pending_mains.push_back(*id);
    return id;
}

std::optional<int16_t> SimAntics::make_away(uint32_t guid)
{
    const auto id = create_object ? create_object(guid, 0) : std::nullopt;
    if (!id) return std::nullopt;
    object_ids.insert(std::upper_bound(object_ids.begin(), object_ids.end(), *id), *id);
    if (place_object) place_object(*id, Put::Away, 0);
    run_init(*id);
    if (m_objects(*id)) pending_mains.push_back(*id);
    return id;
}

void SimAntics::run_init(int16_t id)
{
    VmObject* o = m_objects(id);
    if (!o || !o->private_group) return;
    const auto& functions = m_library.functions(o->private_group, o->definition_instance);
    if (functions.empty() || !functions[0].second) return;
    std::vector<Frame> stack;
    if (!push(stack, functions[0].second, o->private_group, o->semi_group, o->id, {})) return;
    // Its own scratch thread, as with events: the script that made it goes on afterwards.
    Thread scratch;
    scratch.me = id;
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    const size_t outer_steps = m_steps;
    const std::string outer_reason = m_reason;
    m_thread = &scratch;
    m_mode = Mode::Live;
    m_steps = 0;
    m_reason.clear();
    const Step s = execute(stack, *o, std::nullopt);
    if (s == Step::Unknown && !m_reason.empty() && trace) trace(std::format("set-up of {} stopped: {}", id, m_reason));
    m_thread = outer;
    m_mode = outer_mode;
    m_steps = outer_steps;
    m_reason = outer_reason;
}

void SimAntics::start_made(int16_t id, bool set_up)
{
    if (!m_objects(id)) return;
    pending_mains.push_back(id);
    const std::vector<int16_t> parts = make_parts ? make_parts(id) : std::vector<int16_t>{};
    constexpr size_t kCategory = 59;
    // All its tiles are there before any is set up: a hot tub's set-up looks
    // round them for its four ways in.
    for (const int16_t part : parts) object_ids.insert(std::upper_bound(object_ids.begin(), object_ids.end(), part), part);
    if (set_up) run_init(id);
    for (const int16_t part : parts) {
        run_init(part);
        VmObject* p = m_objects(part);
        if (!p) continue;
        pending_mains.push_back(part);
        VmObject* whole = m_objects(id);
        if (whole && whole->definition[11] == 0xFFFF && p->data.size() > kCategory && whole->data.size() > kCategory && p->data[kCategory] && !whole->data[kCategory]) {
            whole->data[kCategory] = p->data[kCategory];
            p->data[kCategory] = 0;
            whole->definition = p->definition; // its GUID stays its own
        }
    }
}

void SimAntics::run_entry(int16_t id, size_t entry, const std::function<void(const PlanStep&)>& animate)
{
    VmObject* o = m_objects(id);
    if (!o || !o->private_group) return;
    const auto& functions = m_library.functions(o->private_group, o->definition_instance);
    if (entry >= functions.size() || !functions[entry].second) return;
    run_scratch(id, functions[entry].second, o->private_group, o->semi_group, {}, animate);
}

void SimAntics::got_up(int16_t sim, int16_t seat)
{
    constexpr uint16_t kStandardExit = 0x0111;
    constexpr size_t kFlags = 8;
    constexpr int kInUse = 1 << 5; // flag 6
    VmObject* o = m_objects(sim);
    if (!o) return;
    // Standing again (person data 0, its posture, 0 for standing). Left
    // sitting, a chair's scripts thought it was in some other seat still.
    for (const size_t k : {size_t{0}, size_t{0x3B}}) {
        if (k < o->person_data.size()) o->person_data[k] = 0;
    }
    if (constexpr size_t k = 0x44; k < o->data.size()) o->data[k] = 0;
    const VmObject* s = m_objects(seat);
    if (!s || s->data.size() <= kFlags || !(s->data[kFlags] & kInUse)) return;
    run_scratch(sim, kStandardExit, s->private_group, s->semi_group, {0}, [](const PlanStep&) {}, seat);
}

bool SimAntics::run_named(int16_t id, const std::string& name)
{
    VmObject* o = m_objects(id);
    if (!o || !o->private_group) return false;
    // (In its own group or its kind's: a stove's are its stove group's.)
    uint16_t tree = m_library.find_by_name(o->private_group, name);
    if (!tree && o->semi_group) tree = m_library.find_by_name(o->semi_group, name);
    if (!tree) return false;
    run_scratch(id, tree, o->private_group, o->semi_group, {}, [](const PlanStep&) {});
    return true;
}

void SimAntics::run_object_threads(int ticks, const std::function<void(int16_t owner, const PlanStep&)>& animate)
{
    if (m_thread) return; // (never from inside a running script)
    finish_removals(); // (asked for by timers and Sims' scripts since)
    constexpr size_t kMain = 1;
    const std::vector<int16_t> starting = std::move(pending_mains);
    pending_mains.clear();
    for (const int16_t id : starting) {
        VmObject* o = m_objects(id);
        if (!o || o->person || !o->private_group || object_threads.count(id)) continue;
        const auto& functions = m_library.functions(o->private_group, o->definition_instance);
        if (functions.size() <= kMain || !functions[kMain].second) continue;
        m_main_starting = id;
        std::vector<int16_t> args;
        if (const auto given = m_main_args.extract(id)) args.push_back(given.mapped());
        Thread t = start(functions[kMain].second, *o, *o, id, args);
        m_main_starting = 0;
        if (!t.done) object_threads.emplace(id, std::move(t));
        else if (!t.error.empty() && trace) trace(std::format("main of {} stopped: {}", id, t.error));
    }
    m_posed_by_maker.clear();
    for (auto it = object_threads.begin(); it != object_threads.end();) {
        Thread& t = it->second;
        // A tick's worth: what it waits for counts down, then it runs on to
        // its next wait (animations and walks taken as done at once).
        bool ticked = false;
        for (int turns = 0; turns < 8 && !t.done && t.waiting(); ++turns) {
            if (!m_objects(t.me)) {
                t.done = true;
                break;
            }
            SimAntics::Wait& w = t.wait;
            if (w.kind == WaitKind::Ticks || w.kind == WaitKind::Idle) {
                if (ticked) break;
                ticked = true;
                if ((w.ticks -= ticks) > 0) break;
                finish_wait(t, true);
            } else if (w.kind == WaitKind::Animate) {
                if (animate) animate(t.me, w.animation);
                finish_wait(t, true);
            } else {
                finish_wait(t, false); // objects don't walk
            }
        }
        finish_removals();
        if (t.done || !m_objects(t.me)) {
            if (!t.error.empty() && trace) trace(std::format("main of {} stopped: {}", it->first, t.error));
            it = object_threads.erase(it);
        } else {
            ++it;
        }
    }
}

SimAntics::LotRun SimAntics::take_lot_run()
{
    LotRun run;
    std::swap(run.object_ids, object_ids);
    std::swap(run.relationships, relationships);
    std::swap(run.timers, timers);
    std::swap(run.object_threads, object_threads);
    std::swap(run.pending_mains, pending_mains);
    std::swap(run.removing_self, removing_self);
    std::swap(run.object_events, object_events);
    std::swap(run.posed_by_maker, m_posed_by_maker);
    std::swap(run.left_inside, m_left_inside);
    std::swap(run.overlay_events, m_overlay_events);
    std::swap(run.temp_tokens, m_temp_tokens);
    return run;
}

void SimAntics::put_lot_run(LotRun run)
{
    object_ids = std::move(run.object_ids);
    relationships = std::move(run.relationships);
    timers = std::move(run.timers);
    object_threads = std::move(run.object_threads);
    pending_mains = std::move(run.pending_mains);
    removing_self = std::move(run.removing_self);
    object_events = std::move(run.object_events);
    m_posed_by_maker = std::move(run.posed_by_maker);
    m_left_inside = std::move(run.left_inside);
    m_overlay_events = std::move(run.overlay_events);
    m_temp_tokens = std::move(run.temp_tokens);
}

void SimAntics::answer_question(Thread& t, int button)
{
    if (t.wait.kind != WaitKind::Question) return;
    if (VmObject* me = m_objects(t.me); me && t.wait.answer_temp >= 0 && button > 0) {
        put(me->temps, t.wait.answer_temp, static_cast<int16_t>(button - 1));
    }
    finish_wait(t, button == 0);
}

void SimAntics::finish_removals()
{
    if (m_thread) return; // (never from inside a running script)
    const std::vector<int16_t> gone = std::move(removing_self);
    removing_self.clear();
    for (const int16_t id : gone) {
        if (m_objects(id)) take_away(id);
    }
    // What was left in something taken away goes with it (a half-eaten pastry
    // on the plate she cleans up), unless a script has moved it since.
    for (size_t k = 0; k < m_left_inside.size(); ++k) { // (it may hold things too)
        const auto [id, container] = m_left_inside[k];
        const VmObject* o = m_objects(id);
        if (!o || o->person || o->container != container) continue;
        // (A new object may have been given the old one's id.)
        const VmObject* holder = m_objects(container);
        if (holder && std::find(holder->slot_contents.begin(), holder->slot_contents.end(), id) != holder->slot_contents.end()) continue;
        take_away(id);
    }
    m_left_inside.clear();
}

void SimAntics::take_away(int16_t id)
{
    contain(id, 0, -1);
    if (!remove_object) return;
    const VmObject* o = m_objects(id);
    const std::vector<int16_t> inside = o ? o->slot_contents : std::vector<int16_t>{};
    remove_object(id);
    // Gone if the engine took it away (it only takes away what scripts made).
    if (m_objects(id)) return;
    object_ids.erase(std::remove(object_ids.begin(), object_ids.end(), id), object_ids.end());
    for (const int16_t child : inside) {
        if (child) m_left_inside.emplace_back(child, id);
    }
}

void SimAntics::run_timers(int ticks, const std::function<void(int16_t owner, const PlanStep&)>& animate)
{
    std::vector<Timer> due;
    for (auto it = timers.begin(); it != timers.end();) {
        it->ticks_left -= ticks;
        if (it->ticks_left > 0) {
            ++it;
            continue;
        }
        due.push_back(*it);
        if (it->looping) {
            it->ticks_left += std::max(1, it->period);
            ++it;
        } else {
            it = timers.erase(it);
        }
    }
    for (Timer& t : due) {
        if (!m_objects(t.owner)) {
            std::erase_if(timers, [&](const Timer& x) { return x.owner == t.owner; });
            continue;
        }
        const int16_t owner = t.owner;
        run_scratch(owner, t.tree, t.private_group, t.semi_group, std::move(t.args), [&](const PlanStep& st) {
            if (animate) animate(owner, st);
        });
    }
}

SimAntics::Step SimAntics::on_timer(const BehaviorInstruction& ins, Frame& f, VmObject& me)
{
    // As the game's tools decode it: start (operand 15: 0), change (1) or
    // stop (2) a timer that runs a tree (3-4) on me after so many ticks
    // (0-1, or temp 1 with flag 0x08 in 5), looping with flag 0x02; its
    // arguments the caller's (flag 0x01) or three data owners (from 6).
    if (m_mode != Mode::Live) return Step::True;
    const uint8_t mode = ins.operands[15], flags = ins.operands[5];
    const uint16_t tree = static_cast<uint16_t>(ins.operands[3] | ins.operands[4] << 8);
    auto same = [&](const Timer& t) { return t.owner == me.id && t.tree == tree; };
    if (mode == 2) {
        std::erase_if(timers, same);
        return Step::True;
    }
    const int ticks = std::max(1, static_cast<int>((flags & 0x08) ? me.temps[1] : static_cast<int16_t>(ins.operands[0] | ins.operands[1] << 8)));
    if (mode == 1) {
        for (Timer& t : timers) {
            if (!same(t)) continue;
            t.period = ticks;
            t.looping = (flags & 0x02) != 0;
            if (flags & 0x04) t.ticks_left = ticks;
            return Step::True;
        }
    }
    Timer t;
    t.owner = me.id;
    t.tree = tree;
    t.private_group = f.private_group;
    t.semi_group = f.semi_group;
    if (flags & 0x01) {
        t.args = f.args;
    } else {
        for (size_t i = 0; i < 3; ++i) {
            t.args.push_back(get(ins.operands[6 + i * 3], static_cast<int16_t>(ins.operands[7 + i * 3] | ins.operands[8 + i * 3] << 8), f, me).value_or(0));
        }
    }
    t.ticks_left = t.period = ticks;
    t.looping = (flags & 0x02) != 0;
    std::erase_if(timers, same);
    if (timers.size() < 4096) timers.push_back(std::move(t));
    return Step::True;
}

void SimAntics::run_scratch(int16_t id, uint16_t tree, uint32_t private_group, uint32_t semi_group, std::vector<int16_t> args,
    const std::function<void(const PlanStep&)>& animate, int16_t stack_object)
{
    VmObject* o = m_objects(id);
    if (!o) return;
    const size_t entry = tree; // (for what a stop is reported as)
    Thread scratch;
    scratch.me = id;
    if (!push(scratch.stack, tree, private_group, semi_group, stack_object ? stack_object : o->id, std::move(args))) return;
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    const size_t outer_steps = m_steps;
    const std::string outer_reason = m_reason;
    m_thread = &scratch;
    m_mode = Mode::Live;
    m_steps = 0;
    m_reason.clear();
    std::optional<Step> resume;
    // (A few waits at most: an entry that waits on and on is a loop, left.)
    for (int waits = 0; waits < 8; ++waits) {
        const Step s = execute(scratch.stack, *o, resume);
        if (s != Step::Wait) {
            if (s == Step::Unknown && !m_reason.empty() && trace) trace(std::format("entry {} of {} stopped: {}", entry, id, m_reason));
            break;
        }
        if (scratch.wait.kind == WaitKind::Animate && animate) animate(scratch.wait.animation);
        scratch.wait = {};
        m_steps = 0;
        resume = Step::True;
        if (!(o = m_objects(id))) break;
    }
    m_thread = outer;
    m_mode = outer_mode;
    m_steps = outer_steps;
    m_reason = outer_reason;
}

void SimAntics::run_immediately(uint16_t tree, int16_t sim, const VmObject& owner, std::vector<int16_t> args,
    const std::function<void(const PlanStep&)>& animate)
{
    run_scratch(sim, tree, owner.private_group, owner.semi_group, std::move(args), animate, owner.id);
}

bool SimAntics::function_allowed(uint16_t check, const VmObject& object, VmObject& me)
{
    // Its parameters are the asking Sim's temps 0 and 1, and what it leaves
    // in the Sim's temps stays: a fridge asks every counter what it can
    // prepare (temp 1 -1: "just say") and each adds its kinds to temp 2,
    // answering no so the search goes on. (Run on a copy, every counter's
    // answer was lost and the fridge offered no meal that needs one.)
    std::vector<Frame> stack;
    if (!push(stack, check, object.private_group, object.semi_group, object.id, {me.temps[0], me.temps[1]})) return true;
    // On a scratch thread, as a check: nothing waits.
    VmObject& who = me;
    Thread scratch;
    scratch.me = me.id;
    Thread* const outer = m_thread;
    const Mode outer_mode = m_mode;
    const size_t outer_steps = m_steps;
    const std::string outer_reason = m_reason;
    m_thread = &scratch;
    m_mode = Mode::Check;
    m_steps = 0;
    m_reason.clear();
    const Step s = execute(stack, who, std::nullopt);
    m_thread = outer;
    m_mode = outer_mode;
    m_steps = outer_steps;
    m_reason = outer_reason;
    return s != Step::False;
}

void SimAntics::contain(int16_t id, int16_t container, int slot)
{
    VmObject* o = m_objects(id);
    if (!o) return;
    if (o->container) {
        if (VmObject* old = m_objects(o->container)) {
            for (int16_t& s : old->slot_contents) if (s == id) s = 0;
        }
    }
    // Scripts read where a thing is from its own data: its container's id
    // (2) and the slot it's in (3), -1 when it's in none, as the lot saves it.
    auto mark = [](VmObject& x, int16_t in, int at) {
        if (x.data.size() > 3) x.data[2] = in, x.data[3] = static_cast<int16_t>(at);
    };
    o->container = 0;
    o->container_slot = -1;
    mark(*o, 0, -1);
    if (!container || slot < 0 || slot > 255) return; // (a chessboard has 67)
    VmObject* c = m_objects(container);
    if (!c) return;
    if (c->slot_contents.size() <= static_cast<size_t>(slot)) c->slot_contents.resize(static_cast<size_t>(slot) + 1, 0);
    int16_t& s = c->slot_contents[static_cast<size_t>(slot)];
    if (s && s != id) {
        if (VmObject* before = m_objects(s)) before->container = 0, before->container_slot = -1, mark(*before, 0, -1);
    }
    s = id;
    o->container = container;
    o->container_slot = slot;
    mark(*o, container, slot);
}

void SimAntics::advance_motives(VmObject& sim, double hours)
{
    if (!sim.motives_known || hours <= 0) return;
    for (size_t i = 0; i < sim.motives.size(); ++i) {
        const VmObject::MotiveChange& c = sim.motive_changes[i];
        if (!c.active || c.per_hour == 0) continue;
        float& m = sim.motives[i];
        // Changes stop at their limit, but don't pull a need back to it.
        if ((c.per_hour > 0 && m >= c.limit) || (c.per_hour < 0 && m <= c.limit)) continue;
        m += static_cast<float>(c.per_hour * hours);
        if ((c.per_hour > 0 && m > c.limit) || (c.per_hour < 0 && m < c.limit)) m = c.limit;
        m = std::clamp(m, -100.0f, 100.0f);
    }
}

bool SimAntics::push(std::vector<Frame>& stack, uint16_t tree, uint32_t private_group, uint32_t semi_group, int16_t stack_object,
    std::vector<int16_t> args)
{
    const uint32_t group = group_for(tree, private_group, semi_group);
    const Behavior* code = group ? m_library.behavior(group, tree) : nullptr;
    if (!code) return false;
    Frame f;
    f.code = code;
    f.locals.assign(code->local_count, 0);
    args.resize(code->arg_count, 0);
    f.args = std::move(args);
    f.stack_object = stack_object;
    f.private_group = private_group;
    f.semi_group = semi_group;
    f.group = group;
    stack.push_back(std::move(f));
    return true;
}

SimAntics::Step SimAntics::call(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me)
{
    Frame& f = stack.back();
    if (stack.size() > static_cast<size_t>(kMaxDepth)) return unknown("scripts nested too deep");
    // The arguments, passed one of four ways (as the game's editors read
    // them): the caller's own, four (data owner, value) pairs, eight
    // numbers, or the temps. Byte 12 picks; it is often left over junk, so
    // only its low bits count.
    std::vector<int16_t> args;
    const uint8_t form = ins.operands[12];
    const bool callers = ins.version > 0 && (form & 0x03) == 0x02;
    const bool pairs = !callers && (form & 0x01) == 0x01 && !(ins.version > 0 && form == 0xFF);
    if (callers) {
        args = f.args;
    } else if (pairs) {
        for (int i = 0; i < 4; ++i) {
            const auto v = get(ins.operands[static_cast<size_t>(i) * 3], static_cast<int16_t>(ins.operand16(static_cast<size_t>(i) * 3 + 1)), f, me);
            if (!v) {
                if (m_mode == Mode::Check || m_stop) return Step::Unknown;
                // An argument that can't be read yet is 0.
                if (m_plan) ++m_plan->assumed;
                if (m_thread) ++m_thread->assumed;
                m_reason.clear();
            }
            args.push_back(v.value_or(0));
        }
    } else {
        bool temps = true;
        for (int i = 0; i < 8; ++i) temps = temps && ins.operands[static_cast<size_t>(i)] == 0xFF;
        if (temps) args.assign(me.temps.begin(), me.temps.end());
        else
            for (int i = 0; i < 8; ++i) {
                // (In the oldest instructions byte 12 isn't part of the seventh.)
                const uint8_t lo = i == 6 && ins.version == 0 ? 0 : ins.operands[static_cast<size_t>(i) * 2];
                args.push_back(static_cast<int16_t>(lo | (ins.operands[static_cast<size_t>(i) * 2 + 1] << 8)));
            }
    }
    const uint32_t private_group = f.private_group, semi_group = f.semi_group;
    const int16_t stack_object = f.stack_object;
    if (!push(stack, ins.opcode, private_group, semi_group, stack_object, std::move(args))) {
        return unknown(std::format("script 0x{:04X} not found", ins.opcode));
    }
    return Step::Pushed;
}

SimAntics::Step SimAntics::execute(std::vector<Frame>& stack, VmObject& me, std::optional<Step> resume)
{
    constexpr size_t kLiveLimit = 100000; // instructions a live thread may run without waiting
    std::optional<Step> returned = resume; // the result for the top frame's current instruction
    for (;;) {
        if (stack.empty()) return m_thread && m_thread->handed_over ? Step::True : Step::False;
        Frame& f = stack.back();
        if (f.code->code.empty()) {
            // An empty script is true.
            stack.pop_back();
            if (stack.empty()) return Step::True;
            returned = Step::True;
            continue;
        }
        if (f.node >= f.code->code.size()) return unknown("script jumped out of range");
        const size_t node = f.node;
        const BehaviorInstruction& ins = f.code->code[node];
        Step s;
        if (returned) {
            s = *returned;
            returned.reset();
        } else {
            const size_t limit = m_mode == Mode::Plan ? kMaxSteps / 10 : m_mode == Mode::Live ? kLiveLimit : kMaxSteps;
            if (++m_steps > limit) return unknown(std::format("{}, in '{}'", m_mode == Mode::Live ? "ran too long without waiting" : "script ran too long", f.code->name));
            if (m_thread) ++m_thread->steps_since_wait;
            m_running = me.id;
            s = ins.opcode >= 0x100 ? call(ins, stack, me) : primitive(ins, stack, me);
            if (s == Step::Unknown && on_gap) {
                on_gap(me.id, std::format("{}: {}", ins.opcode >= 0x100 ? std::string("calling a script") : primitive_name(ins.opcode),
                    m_last_reason));
            }
            if (trace && !stack.empty()) {
                trace(std::format("{:>{}}{} #{} op {:04X} ops {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} -> {} (stack object {})", "",
                    stack.size() * 2, stack.back().code->name, stack.back().node, ins.opcode, ins.operands[0], ins.operands[1],
                    ins.operands[2], ins.operands[3], ins.operands[4], ins.operands[5], ins.operands[6], ins.operands[7],
                    s == Step::True ? "true" : s == Step::False ? "false" : s == Step::Wait ? "wait" : s == Step::Pushed ? "call" : "unknown",
                    stack.back().stack_object));
            }
            if (s == Step::Pushed) continue;
            if (s == Step::Wait) {
                m_thread->steps_since_wait = 0;
                return s;
            }
        }
        Frame& top = stack.back(); // the same frame (the instruction's)
        if (s == Step::Unknown && m_mode != Mode::Check && !m_stop) {
            // Planning or live: what can't be run yet is taken to succeed,
            // except searches through the lot's objects, taken to have
            // found no more (or a loop over them would never end).
            if (m_plan) ++m_plan->assumed;
            if (m_thread) {
                ++m_thread->assumed;
                if (m_thread->assumed_reasons.size() < 8 && !m_reason.empty()) m_thread->assumed_reasons.push_back(m_reason);
            }
            m_reason.clear();
            s = ins.opcode == 0x1F ? Step::False : Step::True;
        }
        if (s == Step::Unknown) {
            if (m_plan) m_stop = true;
            return Step::Unknown;
        }
        uint16_t next = s == Step::True ? ins.on_true : ins.on_false;
        // Planning: an instruction that branches to itself waits for
        // something to change; nothing will while planning, so go on.
        if (m_mode == Mode::Plan && next == node) next = s == Step::True ? ins.on_false : ins.on_true;
        if (next == node) {
            if (m_mode != Mode::Live) return unknown("an instruction loops on itself");
            // A break point that leads to itself is a script's error trap:
            // the game stops the interaction there.
            if (ins.opcode == 0x0F) return unknown(std::format("script '{}' hit its error trap (#{})", top.code->name, node));
            // Live: try again next tick.
            Wait w;
            w.kind = WaitKind::Ticks;
            w.ticks = 1;
            w.rerun = true;
            m_thread->wait = w;
            m_thread->steps_since_wait = 0;
            return Step::Wait;
        }
        if (next == BehaviorInstruction::kReturnTrue || next == BehaviorInstruction::kReturnFalse) {
            const Step r = next == BehaviorInstruction::kReturnTrue ? Step::True : Step::False;
            const bool forced = top.returns_true;
            // Each script has its own stack object: one a called script
            // picks (to read a Sim's age, say) isn't handed back.
            stack.pop_back();
            if (stack.empty()) return r;
            returned = forced ? Step::True : r;
            continue;
        }
        if (next == BehaviorInstruction::kError) {
            if (m_plan) m_stop = true;
            return unknown(std::format("script '{}' ended in error", top.code->name));
        }
        top.node = next;
    }
}

// Object data 29: the room it's in (the game's "Data labels", 0x008D).
constexpr int16_t kRoomData = 29;
// Set by the game itself, never by scripts, and only ever asked "above 0?"
// before a script starts or stops a visual effect (a fireplace's flames, a
// pot's steam): taken as the object being on show, which every object here is.
constexpr int16_t kOnShowData = 55;

std::optional<int16_t> SimAntics::get(uint8_t s, int16_t index, Frame& f, VmObject& me)
{
    auto fail = [&](const char* what) -> std::optional<int16_t> {
        unknown(std::format("can't read {} {} ({}, source {})", source_name(s), index, what, s));
        return std::nullopt;
    };
    VmObject* stack = nullptr;
    if (s == source::StackAttribute || s == source::StackData || s == source::StackSemiAttribute || s == source::StackTemp ||
        s == source::StackPersonData || s == source::StackDefinition || s == source::StackAttributeByParam ||
        s == source::StackPersonDataByTemp || s == source::StackSemiAttributeByParam || s == source::StackMotive ||
        s == source::StackMotiveByTemp) {
        stack = m_objects(f.stack_object);
        // Live and planning, a stack object that isn't there reads as all 0s
        // (loops that follow a chain of objects then end).
        if (!stack) return m_mode == Mode::Check ? fail("no such object") : std::optional<int16_t>(0);
    }
    if (s >= source::MyArrayIterator && s <= source::StackArrayAtTemp) {
        // An object array's iterator, the element it is at, or the element
        // temp 0 names (out of range: 0).
        VmObject* o = &me;
        if (s % 2 == 0) {
            o = m_objects(f.stack_object);
            if (!o) return m_mode == Mode::Check ? fail("no such object") : std::optional<int16_t>(0);
        }
        int16_t* it = array_iterator(*o, index);
        std::vector<int16_t>* a = object_array(*o, index);
        if (!it || !a) return fail("no such array");
        if (s <= source::StackArrayIterator) return *it;
        const int i = s <= source::StackArrayIteratorData ? *it : me.temps[0];
        return i >= 0 && static_cast<size_t>(i) < a->size() ? (*a)[static_cast<size_t>(i)] : int16_t{0};
    }
    if (s == 39 && index == 7) {
        // My temp token (the one Manage Inventory took out): 7 is how many
        // properties it has ("has it 3?" before reading the third).
        const auto it = m_temp_tokens.find(me.id);
        return static_cast<int16_t>(it == m_temp_tokens.end() ? 0 : it->second.token.properties.size());
    }
    std::optional<int16_t> v;
    switch (s) {
    case source::MyAttribute: v = at(me.attributes, index); break;
    case source::StackAttribute: v = at(stack->attributes, index); break;
    case source::MySemiAttribute: v = semi_at(me.semi_attributes, index); break;
    case source::MySlot:
    case source::StackSlot: {
        // What's held in a slot: 0 when nothing is.
        const VmObject* holder = s == source::MySlot ? &me : m_objects(f.stack_object);
        if (!holder) return m_mode == Mode::Check ? fail("no such object") : std::optional<int16_t>(0);
        return at(holder->slot_contents, index).value_or(int16_t{0});
    }
    case source::MySlotByTemp: {
        const auto slot = at(me.temps, index);
        if (!slot) return fail("no such temp");
        return at(me.slot_contents, *slot).value_or(int16_t{0});
    }
    case source::MyData:
        if (index == 11) return me.id; // object id
        if (index == kOnShowData) return 1;
        if (index == kRoomData && room_of) {
            if (const auto room = room_of(me.id)) return *room;
        }
        v = at(me.data, index);
        break;
    case source::StackData:
        if (index == 11) return stack->id;
        if (index == kOnShowData) return 1;
        if (index == kRoomData && room_of) {
            if (const auto room = room_of(stack->id)) return *room;
        }
        v = at(stack->data, index);
        break;
    case source::StackSemiAttribute: v = semi_at(stack->semi_attributes, index); break;
    case source::Global:
        if (auto g = globals.find(index); g != globals.end()) return g->second;
        return fail("not tracked yet");
    case source::Literal: return index;
    case source::Temp: v = at(me.temps, index); break;
    case source::Param: v = at(f.args, index); break;
    case source::StackObjectId: return f.stack_object;
    case source::TempByTemp:
        if (auto i = at(me.temps, index)) v = at(me.temps, *i);
        break;
    case source::StackTemp: v = at(stack->temps, index); break;
    case source::MyMotive:
    case source::StackMotive:
    case source::StackMotiveByTemp: {
        const VmObject& who = s == source::MyMotive ? me : *stack;
        int i = index;
        if (s == source::StackMotiveByTemp) {
            const auto t = at(me.temps, index);
            if (!t) return fail("no such temp");
            i = *t;
        }
        if (!who.motives_known) return fail("needs not known");
        if (i < 0 || i >= static_cast<int>(who.motives.size())) return fail("no such need");
        return static_cast<int16_t>(std::lround(who.motives[static_cast<size_t>(i)]));
    }
    case source::MyPersonData: v = at(me.person_data, index); break;
    case source::StackPersonData: v = at(stack->person_data, index); break;
    case source::StackDefinition: v = at(stack->definition, index); break;
    case source::StackAttributeByParam:
        if (auto i = at(f.args, index)) v = at(stack->attributes, *i);
        break;
    case source::Local: v = at(f.locals, index); break;
    case source::CheckTreeAdRange:
    case source::CheckTreeAdPersonality:
    case source::CheckTreeAdMin:
        // What a check script tells autonomy about its interaction: kept
        // for the script to read back, unused otherwise.
        if (auto a = m_advert.find(s << 16 | static_cast<uint16_t>(index)); a != m_advert.end()) return a->second;
        return int16_t{0};
    case source::Constant: {
        // Which table: the high bits pick the scope (own, shared, global), the
        // low seven bits the entry.
        const int table = static_cast<uint16_t>(index) >> 7, key = index & 0x7F;
        uint16_t id = 0;
        uint32_t group = 0;
        if (table < 64) id = static_cast<uint16_t>(0x1000 + table), group = f.private_group;
        else if (table < 128) id = static_cast<uint16_t>(0x2000 + table - 64), group = f.semi_group;
        else if (table < 192) id = static_cast<uint16_t>(0x100 + table - 128), group = group_ids::GlobalBehavior;
        const BehaviorConstants* c = group ? m_library.constants(group, id) : nullptr;
        if (!c) return fail("no such constants");
        v = at(c->values, key);
        break;
    }
    case source::MyPersonDataByTemp:
        if (auto i = at(me.temps, index)) v = at(me.person_data, *i);
        break;
    case 35: { // the stack object's function (an entry of its function table): its script, 0 if it has none
        // Asked "is it 0?": whether a counter prepares food (18), a stove
        // cooks (19), a chair seats (26), something can be cleaned (28).
        const VmObject* o = m_objects(f.stack_object);
        if (!o || !o->private_group || index < 0) return int16_t{0};
        const auto& functions = m_library.functions(o->private_group, o->definition_instance);
        return static_cast<size_t>(index) < functions.size() ? static_cast<int16_t>(functions[static_cast<size_t>(index)].second) : int16_t{0};
    }
    case source::StackPersonDataByTemp:
        if (auto i = at(me.temps, index)) v = at(stack->person_data, *i);
        break;
    case 0x31: { // the stack object's slot numbered by a temp: what's in it, 0 for nothing
        const VmObject* holder = m_objects(f.stack_object);
        const auto i = at(me.temps, index);
        if (!holder || !i) return m_mode == Mode::Check ? fail("no such object") : std::optional<int16_t>(0);
        return at(holder->slot_contents, *i).value_or(int16_t{0});
    }
    case 0x2F: {
        // "Constants [temp]": an entry of a constants table picked by a
        // temp. The index is the table, shifted up 3, and the temp below:
        // bits 13 and up the scope (0 own, 1 shared, 2 global), 3-12 the
        // table, 0-2 which temp holds the entry. (A dining chair's get-in
        // reads whether to play mirrored so, by the side the Sim is on: a
        // Sim on its west plays the get-in from the east mirrored.)
        const int scope = static_cast<uint16_t>(index) >> 13, table = (static_cast<uint16_t>(index) >> 3) & 0x3FF;
        const auto key = at(me.temps, index & 7);
        uint16_t id = 0;
        uint32_t group = 0;
        if (scope == 0) id = static_cast<uint16_t>(0x1000 + table), group = f.private_group;
        else if (scope == 1) id = static_cast<uint16_t>(0x2000 + table), group = f.semi_group;
        else if (scope == 2) id = static_cast<uint16_t>(0x100 + table), group = group_ids::GlobalBehavior;
        const BehaviorConstants* c = group && key ? m_library.constants(group, id) : nullptr;
        if (c && *key >= 0) v = at(c->values, *key);
        if (v) break;
        // Not found (the idle system reads its counts so, from tables not
        // all objects have): live, one, so it picks a kind rather than
        // trying each forever.
        if (m_mode == Mode::Check) return fail("no such constant");
        return int16_t{1};
    }
    case source::StackSemiAttributeByParam:
        if (auto i = at(f.args, index)) v = semi_at(stack->semi_attributes, *i);
        break;
    case source::NeighborInStack:
    case source::NeighborPersonData:
        // The stack object holds a neighbor id here, not an object.
        if (neighbor_data) v = neighbor_data(f.stack_object, index, s == source::NeighborPersonData);
        break;
    case source::RoomByTemp0:
        // Temp 0 holds a room (as object data 29 gives it).
        if (room_value) {
            if (auto room = at(me.temps, 0)) v = room_value(*room, index);
        }
        break;
    default: return fail("not supported yet");
    }
    if (!v) {
        // Live and planning, the values objects haven't saved yet start at 0.
        const bool grows = s == source::MyAttribute || s == source::StackAttribute || s == source::MySemiAttribute ||
            s == source::StackSemiAttribute || s == source::MyData || s == source::StackData;
        // (So does a check, about an object whose others are known: Mortimer
        // had none saved, and what he could be asked couldn't be told.)
        const bool mine = s == source::MyAttribute || s == source::MySemiAttribute || s == source::MyData;
        const bool known = mine ? !me.data.empty() : stack && !stack->data.empty();
        if ((m_mode != Mode::Check || known) && grows && index >= 0 && index < 512) return int16_t{0};
        return fail("out of range or not known");
    }
    return v;
}

bool SimAntics::set(uint8_t s, int16_t index, int16_t value, Frame& f, VmObject& me)
{
    // Live and planning, objects' values grow to take what scripts write.
    auto put = [this](auto& values, int i, int16_t v) {
        if constexpr (requires { values.resize(size_t{}); }) {
            if (m_mode != Mode::Check && i >= 0 && i < 512 && static_cast<size_t>(i) >= values.size()) values.resize(static_cast<size_t>(i) + 1, 0);
        }
        return genie::put(values, i, v);
    };
    VmObject* stack = nullptr;
    if (s == source::StackAttribute || s == source::StackData || s == source::StackSemiAttribute || s == source::StackTemp ||
        s == source::StackMotive || s == source::StackPersonData || s == source::StackAttributeByParam ||
        s == source::StackSemiAttributeByParam || s == source::StackPersonDataByTemp || s == source::StackMotiveByTemp) {
        stack = m_objects(f.stack_object);
        if (!stack) return false;
    }
    auto motive = [&](VmObject& who, int i) {
        if (!who.motives_known || i < 0 || i >= static_cast<int>(who.motives.size())) return false;
        who.motives[static_cast<size_t>(i)] = std::clamp(static_cast<float>(value), -100.0f, 100.0f);
        return true;
    };
    if (s >= source::MyArrayIterator && s <= source::StackArrayAtTemp) {
        VmObject* o = s % 2 == 0 ? m_objects(f.stack_object) : &me;
        if (!o) return false;
        int16_t* it = array_iterator(*o, index);
        std::vector<int16_t>* a = object_array(*o, index);
        if (!it || !a) return false;
        if (s <= source::StackArrayIterator) {
            *it = value;
            return true;
        }
        const int i = s <= source::StackArrayIteratorData ? *it : me.temps[0];
        if (i < 0 || i >= 1024) return false;
        if (static_cast<size_t>(i) >= a->size()) {
            if (m_mode == Mode::Check) return false;
            a->resize(static_cast<size_t>(i) + 1, 0);
        }
        (*a)[static_cast<size_t>(i)] = value;
        return true;
    }
    switch (s) {
    case source::MyAttribute: return put(me.attributes, index, value);
    case source::StackAttribute: return put(stack->attributes, index, value);
    case source::MySemiAttribute: return semi_put(me.semi_attributes, index, value);
    case source::MyData: return put(me.data, index, value);
    case source::StackData: return put(stack->data, index, value);
    case source::StackSemiAttribute: return semi_put(stack->semi_attributes, index, value);
    case source::Temp: return put(me.temps, index, value);
    case source::Param: return put(f.args, index, value);
    case source::StackObjectId: f.stack_object = value; return true;
    case source::TempByTemp:
        if (auto i = at(me.temps, index)) return put(me.temps, *i, value);
        return false;
    case source::StackTemp: return put(stack->temps, index, value);
    case source::Local: return put(f.locals, index, value);
    case source::CheckTreeAdRange:
    case source::CheckTreeAdPersonality:
    case source::CheckTreeAdMin: m_advert[s << 16 | static_cast<uint16_t>(index)] = value; return true;
    case source::MyPersonData: return put(me.person_data, index, value);
    case source::StackPersonData: return put(stack->person_data, index, value);
    case source::MyMotive: return motive(me, index);
    case source::StackMotive: return motive(*stack, index);
    case source::MyPersonDataByTemp:
        if (auto i = at(me.temps, index)) return put(me.person_data, *i, value);
        return false;
    case source::StackPersonDataByTemp:
        if (auto i = at(me.temps, index)) return put(stack->person_data, *i, value);
        return false;
    case source::StackMotiveByTemp:
        if (auto i = at(me.temps, index)) return motive(*stack, *i);
        return false;
    case source::StackAttributeByParam:
        if (auto i = at(f.args, index)) return put(stack->attributes, *i, value);
        return false;
    case source::StackSemiAttributeByParam:
        if (auto i = at(f.args, index)) return semi_put(stack->semi_attributes, *i, value);
        return false;
    case source::Global:
        // Scripts keep a few lot-wide values here (error flags, the last
        // button pressed); the clock and the household's are set each tick.
        if (m_mode == Mode::Check) return false;
        globals[index] = value;
        return true;
    default: return false;
    }
}

SimAntics::Step SimAntics::primitive(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me)
{
    Frame& f = stack.back();
    auto truth = [](bool b) { return b ? Step::True : Step::False; };
    switch (ins.opcode) {
    case 0x02: { // Expression
        const int16_t lhs_index = static_cast<int16_t>(ins.operand16(0)), rhs_index = static_cast<int16_t>(ins.operand16(2));
        const uint8_t op = ins.operands[5], lhs_source = ins.operands[6], rhs_source = ins.operands[7];
        auto rhs = get(rhs_source, rhs_index, f, me);
        if (!rhs) return Step::Unknown;
        // Plain assignment doesn't read its left side.
        std::optional<int16_t> lhs;
        if (op != 5 && op != 20 && op != 21) {
            lhs = get(lhs_source, lhs_index, f, me);
            if (!lhs) return Step::Unknown;
        }
        const int l = lhs.value_or(0), r = *rhs;
        auto store = [&](int v) {
            if (set(lhs_source, lhs_index, static_cast<int16_t>(v), f, me)) return Step::True;
            // Why, for the gap reports.
            std::string why = std::format("index {}", lhs_index);
            const bool stack_kind = lhs_source == source::StackAttribute || lhs_source == source::StackData ||
                lhs_source == source::StackSemiAttribute || lhs_source == source::StackTemp || lhs_source == source::StackMotive ||
                lhs_source == source::StackPersonData || lhs_source == source::StackAttributeByParam ||
                lhs_source == source::StackSemiAttributeByParam || lhs_source == source::StackPersonDataByTemp;
            if (stack_kind && !m_objects(f.stack_object)) why = std::format("no object {} in the stack object", f.stack_object);
            else if (m_mode == Mode::Check) why += ", in a check";
            return unknown(std::format("can't write {} ({})", source_name(lhs_source), why));
        };
        switch (op) {
        case 0: return truth(l > r);
        case 1: return truth(l < r);
        case 2: return truth(l == r);
        case 3: return store(l + r);
        case 4: return store(l - r);
        case 5: return store(r);
        case 6: return store(l * r);
        case 7: return r == 0 ? unknown("division by zero") : store(l / r);
        case 8: return truth(r > 0 && r <= 16 && (l & (1 << (r - 1))) != 0);
        case 9: return store(r > 0 && r <= 16 ? l | (1 << (r - 1)) : l);
        case 10: return store(r > 0 && r <= 16 ? l & ~(1 << (r - 1)) : l);
        case 11: {
            const Step s = store(l + 1);
            return s == Step::Unknown ? s : truth(l + 1 < r);
        }
        case 12: return r == 0 ? unknown("modulo by zero") : store(l % r);
        case 13: return store(l & r);
        case 14: return truth(l >= r);
        case 15: return truth(l <= r);
        case 16: return truth(l != r);
        case 17: {
            const Step s = store(l - 1);
            return s == Step::Unknown ? s : truth(l - 1 > r);
        }
        case 18: return store(l | r);
        case 19: return store(l ^ r);
        case 20: return store(std::abs(r));
        case 21: {
            // Two halves at once, a GUID as a rule: the job a Sim takes gets
            // the career object's.
            const auto high = get(rhs_source, rhs_index + 1, f, me);
            if (!high) return Step::Unknown;
            const Step s = store(r);
            if (s != Step::True) return s;
            return set(lhs_source, lhs_index + 1, *high, f, me) ? Step::True : unknown("can't write a GUID's high half");
        }
        default: return unknown(std::format("expression operator {} not supported yet", op));
        }
    }
    case 0x20: { // Test Object Type: does the object an id names have this GUID?
        uint32_t guid = 0;
        for (int i = 0; i < 4; ++i) guid |= static_cast<uint32_t>(ins.operands[static_cast<size_t>(i)]) << (8 * i);
        const auto id = get(ins.operands[6], static_cast<int16_t>(ins.operand16(4)), f, me);
        if (!id) return Step::Unknown;
        // Operand 7 bit 2: the id is a neighbor's, and bit 1 asks for the
        // template it was made from ("is this townie a shop clerk?").
        if (ins.operands[7] & 0x02) {
            const auto guids = neighbor_guids ? neighbor_guids(*id) : std::nullopt;
            if (!guids) return neighbor_guids ? Step::False : unknown("the neighborhood's Sims aren't known");
            return truth((ins.operands[7] & 0x01 ? guids->second : guids->first) == guid);
        }
        // A multi-tile object's tile is one of the whole object's kind too: a
        // toilet stall's scripts ask for the stall and hold its toilet tile.
        const VmObject* o = m_objects(*id);
        return truth(o && (o->guid == guid || (o->definition[10] != 0 && master_guid && master_guid(*o) == guid)));
    }
    case 0x08: { // Random Number: a value from 0 up to (not including) the range
        const auto range = get(static_cast<uint8_t>(ins.operand16(6)), static_cast<int16_t>(ins.operand16(4)), f, me);
        if (!range) return Step::Unknown;
        // Out of nothing: 0. (A teddy bear carried about picks among none.)
        if (*range <= 0) return set(static_cast<uint8_t>(ins.operand16(2)), static_cast<int16_t>(ins.operand16(0)), 0, f, me) ? Step::True : unknown("can't store a random number");
        m_random ^= m_random << 13;
        m_random ^= m_random >> 17;
        m_random ^= m_random << 5;
        const int16_t v = static_cast<int16_t>(m_random % static_cast<uint32_t>(*range));
        return set(static_cast<uint8_t>(ins.operand16(2)), static_cast<int16_t>(ins.operand16(0)), v, f, me) ? Step::True
                                                                                                       : unknown("can't store a random number");
    }
    case 0x1F: { // Set to Next: the next object (by id) of a kind after the one held
        uint32_t guid = 0;
        for (int i = 0; i < 4; ++i) guid |= static_cast<uint32_t>(ins.operands[static_cast<size_t>(i)]) << (8 * i);
        const uint8_t flags = ins.operands[4];
        const int kind = flags & 0x7F;
        // Where the id is held: the stack object unless the flags say otherwise.
        uint8_t owner = source::StackObjectId;
        int16_t index = 0;
        if (flags & 0x80) {
            owner = ins.operands[5];
            index = static_cast<int16_t>(ins.operands[7] | ins.operands[8] << 8);
        }
        const auto current = get(owner, index, f, me);
        if (!current) return Step::Unknown;
        // Checks on the id held rather than searches.
        if (kind == 26 || kind == 30) {
            const VmObject* o = *current ? m_objects(*current) : nullptr;
            // (The remote control car's driver is a person to the scripts:
            // told it wasn't, they took the toy for wrecked and it was gone.)
            constexpr size_t kType = 9;
            constexpr int kPersonType = 2;
            return truth(o && (kind == 26 || o->person || o->definition[kType] == kPersonType));
        }
        if (kind == 3) {
            // The next part of the same multi-tile object, round and round.
            // Parts' definitions share a group and a master id (field 10);
            // one placed object's parts were given ids together and stand
            // side by side.
            constexpr size_t kMasterId = 10;
            const VmObject* o = *current ? m_objects(*current) : nullptr;
            if (!o || !o->private_group || o->definition[kMasterId] == 0) return Step::False;
            const auto here = where ? where(o->id) : std::nullopt;
            // (Ids alone don't do: a piano's four were 184, 185, 201 and 206.
            // Gone round from the first, it never came back to it, and nobody
            // could play.)
            constexpr int kNear = 16;
            const auto whole = whole_of ? whole_of(o->id) : std::nullopt;
            std::vector<int16_t> parts;
            for (int16_t id : object_ids) {
                const VmObject* p = m_objects(id);
                const int16_t lead = o->part_of ? o->part_of : o->id;
                const bool together = p && (p->part_of ? p->part_of : p->id) == lead;
                if (!p || p->person || p->private_group != o->private_group || p->definition[kMasterId] != o->definition[kMasterId] ||
                    (!whole && !together && std::abs(id - o->id) > kNear)) {
                    continue;
                }
                if (whole) {
                    if (whole_of(id) == whole) parts.push_back(id);
                    continue;
                }
                if (here) {
                    // Beside it on the lot. One not on show (another piano's
                    // parts, kept off the lot) isn't: counted in, the round
                    // went on to its parts and never came back.
                    const auto there = where(id);
                    if (!together && !there) continue;
                    if (there && (there->level != here->level || std::hypot(there->x - here->x, there->y - here->y) > 4.5f)) continue;
                }
                parts.push_back(id);
            }
            // Round and round the parts, as the game does: a multi-tile
            // object saved with one part (single beds) comes back to itself.
            if (parts.empty()) return Step::False;
            int16_t next = parts.front();
            for (int16_t id : parts) {
                if (id > *current) {
                    next = id;
                    break;
                }
            }
            return set(owner, index, next, f, me) ? Step::True : unknown("can't store the next part");
        }
        if (kind == 11) { // the next lot (by id) after the one held
            if (!lot_zoning) return unknown("the neighbourhood's lots aren't known");
            std::optional<int16_t> next;
            for (const auto& [lot, zoning] : lot_zoning()) {
                if (lot > *current && (!next || lot < *next)) next = lot;
            }
            if (!next) return Step::False;
            return set(owner, index, *next, f, me) ? Step::True : unknown("can't store the next lot");
        }
        if (kind == 8) { // the next object on the same tile as the one held, round and round
            const auto here = where ? where(*current ? *current : me.id) : std::nullopt;
            if (!here) return unknown("where objects are isn't known");
            std::vector<int16_t> same;
            for (int16_t id : object_ids) {
                const auto p = where(id);
                if (p && p->level == here->level && std::floor(p->x) == std::floor(here->x) && std::floor(p->y) == std::floor(here->y)) same.push_back(id);
            }
            if (same.empty()) return Step::False;
            int16_t next = same.front();
            for (int16_t id : same) {
                if (id > *current) {
                    next = id;
                    break;
                }
            }
            return set(owner, index, next, f, me) ? Step::True : unknown("can't store the next object");
        }
        if (kind == 9) {
            // The next object on a tile beside (not across a corner from) the
            // object in a local: the chairs round a table. Side by side,
            // then by id on each tile.
            const auto anchor = at(f.locals, ins.operands[6]);
            const auto here = anchor && where ? where(*anchor) : std::nullopt;
            if (!here) return where ? Step::False : unknown("where objects are isn't known");
            const int ax = static_cast<int>(std::floor(here->x)), ay = static_cast<int>(std::floor(here->y));
            std::vector<int16_t> beside;
            // Not what is held in another's slot (a Sim seated in a chair)
            // or takes up no room (flag 0x04: a conversation's marker):
            // counted in, the search for a free dining chair went from the
            // taken chair to the Sim in it and back to the chair, forever.
            constexpr size_t kFlags = 8;
            constexpr int16_t kZeroExtent = 0x04;
            auto on_tile = [&](int16_t id) {
                const VmObject* o = m_objects(id);
                return o && o->container == 0 && (o->data.size() <= kFlags || (o->data[kFlags] & kZeroExtent) == 0);
            };
            // North, east, south, west: -x, +y, +x, -y here. A Sim standing on
            // a tile comes before what else is there: after it, the same
            // search went round the taken chair and the Sim beside it forever.
            for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{0, 1}, std::pair{1, 0}, std::pair{0, -1}}) {
                for (const bool people : {true, false}) {
                    for (int16_t id : object_ids) {
                        if (id == *anchor || !on_tile(id) || m_objects(id)->person != people) continue;
                        const auto p = where(id);
                        if (p && p->level == here->level && static_cast<int>(std::floor(p->x)) == ax + dx &&
                            static_cast<int>(std::floor(p->y)) == ay + dy) {
                            beside.push_back(id);
                        }
                    }
                }
            }
            auto it = *current ? std::find(beside.begin(), beside.end(), *current) : beside.end();
            it = it == beside.end() ? (*current ? beside.end() : beside.begin()) : it + 1;
            if (it == beside.end()) return Step::False;
            return set(owner, index, *it, f, me) ? Step::True : unknown("can't store the next object");
        }
        if (kind == 6 || kind == 12) {
            // The next object of a category (its object data 59: food menus
            // are 40, bookcases ...): the one in the first parameter ("obj
            // with category == sp 0", the closest bookcase), or in temp 0.
            constexpr size_t kKind = 59;
            int16_t want = me.temps[0];
            if (kind == 6) {
                const auto p = at(f.args, 0);
                if (!p) return unknown("set to next by category: no parameter 0");
                want = *p;
            }
            for (int16_t id : object_ids) {
                if (id <= *current) continue;
                const VmObject* o = m_objects(id);
                if (!o || o->person || o->data.size() <= kKind || o->data[kKind] != want) continue;
                return set(owner, index, id, f, me) ? Step::True : unknown("can't store the next object");
            }
            return Step::False;
        }
        if (kind == 24 || kind == 25) {
            // 24: the next object within temp 0 tiles of me that I can see
            // (on my level, in my room); 25: the next object in the room
            // in temp 0.
            const auto here = where ? where(me.id) : std::nullopt;
            if (!here || (kind == 25 && !room_of)) return unknown("where objects are isn't known");
            const auto my_room = room_of ? room_of(me.id) : std::nullopt;
            for (int16_t id : object_ids) {
                if (id <= *current || id == me.id) continue;
                const auto p = where(id);
                if (!p) continue;
                const auto room = room_of ? room_of(id) : std::nullopt;
                if (kind == 25) {
                    if (!room || *room != me.temps[0]) continue;
                } else if (p->level != here->level || std::hypot(p->x - here->x, p->y - here->y) > me.temps[0] ||
                           (my_room && room && *room != *my_room)) {
                    continue;
                }
                return set(owner, index, id, f, me) ? Step::True : unknown("can't store the next object");
            }
            return Step::False;
        }
        if (kind == 5) { // the next neighbor id
            for (int16_t n : neighbor_ids) {
                if (n <= *current) continue;
                return set(owner, index, n, f, me) ? Step::True : unknown("can't store the next neighbor");
            }
            return Step::False;
        }
        if (kind == 17) {
            // The next neighbor of the family in temp 0 (their person data
            // 61, family number): the townies a shop picks its clerk from.
            constexpr int kFamily = 61;
            if (!neighbor_data) return unknown("the neighborhood's Sims aren't known");
            for (int16_t n : neighbor_ids) {
                if (n <= *current) continue;
                const auto family = neighbor_data(n, kFamily, true);
                if (!family || *family != me.temps[0]) continue;
                return set(owner, index, n, f, me) ? Step::True : unknown("can't store the next neighbor");
            }
            return Step::False;
        }
        if (kind == 29) return truth(std::binary_search(neighbor_ids.begin(), neighbor_ids.end(), *current));
        if (kind == 28 || kind == 36) {
            // The next neighbor the one in temp 0 has a relationship with:
            // 28, family (its number 3, how they're related, isn't 0); 36,
            // with any of the state bits in temp 1 (married, engaged...).
            if (!neighbor_relationship) return unknown("the neighborhood's relationships aren't known");
            for (int16_t n : neighbor_ids) {
                if (n <= *current || n == me.temps[0]) continue;
                const bool match = kind == 28 ? neighbor_relationship(me.temps[0], n, 3).value_or(0) != 0
                                              : (neighbor_relationship(me.temps[0], n, 1).value_or(0) & me.temps[1]) != 0;
                if (!match) continue;
                return set(owner, index, n, f, me) ? Step::True : unknown("can't store the next neighbor");
            }
            return Step::False;
        }
        if (kind == 14 || kind == 15) {
            // The career of a Sim (14: the Sim's object held; 15: a neighbor),
            // as the object whose scripts and tables describe it. Person data
            // 89 and 90 are its GUID. The game has one of each career about;
            // here it's made, off the lot, when first asked for.
            constexpr size_t kCareer = 89;
            uint32_t career = 0;
            if (kind == 14) {
                const VmObject* sim = *current ? m_objects(*current) : nullptr;
                if (!sim || !sim->person || sim->person_data.size() <= kCareer + 1) return Step::False;
                career = static_cast<uint16_t>(sim->person_data[kCareer]) | static_cast<uint32_t>(static_cast<uint16_t>(sim->person_data[kCareer + 1])) << 16;
            } else {
                if (!neighbor_data) return unknown("the neighborhood's Sims aren't known");
                const auto low = neighbor_data(*current, kCareer, true), high = neighbor_data(*current, kCareer + 1, true);
                if (!low || !high) return Step::False;
                career = static_cast<uint16_t>(*low) | static_cast<uint32_t>(static_cast<uint16_t>(*high)) << 16;
            }
            if (!career) return Step::False;
            std::optional<int16_t> found;
            for (const int16_t id : object_ids) {
                if (const VmObject* o = m_objects(id); !found && o && o->guid == career) found = id;
            }
            if (!found) found = make_away(career);
            if (!found) return Step::False;
            return set(owner, index, *found, f, me) ? Step::True : unknown("can't store the career");
        }
        if (kind == 18) { // object of the GUID in temps 0 and 1
            guid = static_cast<uint16_t>(me.temps[0]) | static_cast<uint32_t>(static_cast<uint16_t>(me.temps[1])) << 16;
        } else if (kind > 4) {
            return unknown(std::format("\"{}\" ({}) not supported yet", m_library.text(0x7FE59FD0, 0xA4, static_cast<uint16_t>(kind)), kind));
        }
        for (int16_t id : object_ids) {
            if (id <= *current) continue;
            const VmObject* o = m_objects(id);
            if (!o) continue;
            const bool match = kind == 0 || (kind == 1 && o->person) || (kind == 2 && !o->person) || ((kind == 4 || kind == 18) && o->guid == guid);
            if (!match) continue;
            return set(owner, index, id, f, me) ? Step::True : unknown("can't store the next object");
        }
        return Step::False;
    }
    case 0x25: // Test Sim Interacting With: nothing else runs interactions yet
        return stand_in(ins.opcode, Step::False);
    case 0x1A: { // Relationship: between two objects (or Sims' neighbour ids), one number of it
        // Operands: which number (between Sims 0 how they feel about each
        // other from day to day, 1 its state bits, 2 the lasting feeling, 3
        // how they're related), the mode (flag 0x02: A and B are neighbour
        // ids, not objects; flag 0x04 writes the value,
        // otherwise it's read: the scripts write constants only with it,
        // and read into temps and locals without it, a taxi call linking
        // its riders to the travel controller with 4, a car asking whether
        // it's for a Sim with 1), then where A, B and the value are.
        const auto a = get(ins.operands[2], static_cast<int16_t>(ins.operand16(3)), f, me);
        const auto b = get(ins.operands[5], static_cast<int16_t>(ins.operand16(6)), f, me);
        if (!a || !b) return Step::Unknown;
        const uint8_t value_source = ins.operands[8];
        const int16_t value_index = static_cast<int16_t>(ins.operand16(9));
        const bool writes = (ins.operands[1] & 0x04) != 0, must_exist = (ins.operands[1] & 0x01) != 0;
        const int which = ins.operands[0];
        const auto feeling = [&](int16_t v) { return which == 0 || which == 2 ? static_cast<int16_t>(std::clamp<int>(v, -100, 100)) : v; };
        // Two Sims: what they are to each other in the neighborhood.
        const auto neighbor = [&](int16_t id) -> std::optional<int16_t> {
            constexpr size_t kNeighborId = 31;
            if (ins.operands[1] & 0x02) return id;
            const VmObject* sim = m_objects(id);
            if (!sim || !sim->person || sim->person_data.size() <= kNeighborId || sim->person_data[kNeighborId] == 0) return std::nullopt;
            return sim->person_data[kNeighborId];
        };
        if (const auto from = neighbor(*a), to = neighbor(*b); from && to && which <= 3 && neighbor_relationship) {
            const auto now = neighbor_relationship(*from, *to, which);
            if (!now && must_exist) return Step::False;
            if (!writes) return set(value_source, value_index, now.value_or(0), f, me) ? Step::True : unknown("can't store a relationship");
            const auto v = get(value_source, value_index, f, me);
            if (!v) return Step::Unknown;
            if (set_neighbor_relationship && m_mode == Mode::Live) set_neighbor_relationship(*from, *to, which, feeling(*v));
            return Step::True;
        }
        const uint64_t key = static_cast<uint64_t>(static_cast<uint16_t>(*a)) << 32 | static_cast<uint64_t>(static_cast<uint16_t>(*b)) << 16 |
            ins.operands[0];
        // Flag 0x01, reading: no, if the two have nothing between them, and
        // the value is left alone. A cashier looks for the register it was
        // hired for among those of a category in the same temp.
        if ((ins.operands[1] & 0x05) == 0x01 && !relationships.contains(key)) return Step::False;
        int16_t& r = relationships[key];
        if (writes) {
            const auto v = get(value_source, value_index, f, me);
            if (!v) return Step::Unknown;
            r = feeling(*v);
            return Step::True;
        }
        return set(value_source, value_index, r, f, me) ? Step::True : unknown("can't store a relationship");
    }
    case 0x2E: { // Snap: the Sim to a slot of the stack object (operands: index, scope, flags)
        // Where the Sim is put is where its next animations are played from.
        // Flags (operand 4): 0x08 the slot number is in temp 0, 0x10 only
        // test whether the Sim could be put there (a chair trying the ways
        // out before it picks one).
        const uint8_t flags = ins.operands[4];
        const bool test_only = flags & 0x10;
        if (m_mode != Mode::Live || !snap_sim) return Step::True;
        const VmObject* o = m_objects(f.stack_object);
        if (o && !o->person && !me.person && f.stack_object == me.id && ins.operand16(2) == 3) {
            // An object to a slot of its own: a car on to the end of its
            // drive ("slot_travel_drive"), the way it goes along the road.
            const auto& slots = m_library.routing_slots(o->private_group, o->definition[20]);
            const int which = flags & 0x08 ? at(me.temps, 0).value_or(-1) : static_cast<int16_t>(ins.operand16(0));
            if (which < 0 || static_cast<size_t>(which) >= slots.size()) return Step::False;
            if (!snap_self) return Step::True;
            constexpr int kPrimitiveResult = 52;
            const int why = snap_self(me.id, slots[static_cast<size_t>(which)], test_only);
            put(me.data, kPrimitiveResult, static_cast<int16_t>(why));
            return why == 0 ? Step::True : Step::False;
        }
        if (!o || o->person || f.stack_object == me.id) return Step::True; // a Sim snapping itself, or to another Sim: left as it is
        const uint16_t scope = ins.operand16(2);
        const int16_t index = static_cast<int16_t>(ins.operand16(0));
        std::optional<BehaviorLibrary::RoutingSlot> slot;
        SnapTo how = SnapTo::RoutingSlot;
        switch (scope) {
        case 1: how = SnapTo::Contained; break;
        case 2: how = SnapTo::InFront; break;
        case 0:
        case 3: {
            const int which = flags & 0x08 ? at(me.temps, 0).value_or(-1) : scope == 0 ? get(source::Param, index, f, me).value_or(-1) : index;
            const auto& slots = m_library.routing_slots(o->private_group, o->definition[20]);
            if (which >= 0 && static_cast<size_t>(which) < slots.size()) slot = slots[static_cast<size_t>(which)];
            if (!slot) return Step::False;
            break;
        }
        default: return Step::True; // the game's global slots: not read yet, the Sim stays put
        }
        if (test_only) return !snap_free || snap_free(me.id, f.stack_object, how, slot) ? Step::True : Step::False;
        if (!snap_sim(me.id, f.stack_object, how, slot)) return Step::False;
        // Into the object's seat (or the container slot its routing slot
        // names), or out of whatever held the Sim.
        const int target = how == SnapTo::Contained ? 0 : slot ? slot->snap_target : -1;
        contain(me.id, target >= 0 ? f.stack_object : int16_t{0}, target);
        return Step::True;
    }
    case 0x16: // Turn Body Towards: routing leaves the Sim facing the way its slot says already
        return Step::True;
    case 0x31: { // Notify the Stack Object out of Idle
        // Its "notified out of idle" flag (object data 8, 0x40), which its
        // Idle for Input loop ("Wait For Notify") looks for each tick.
        if (m_mode != Mode::Live) return Step::True;
        VmObject* o = m_objects(f.stack_object);
        constexpr int kFlags = 8;
        if (o) {
            if (auto v = at(o->data, kFlags)) put(o->data, kFlags, static_cast<int16_t>(*v | 0x40));
        }
        return Step::True;
    }
    case 0x01: // Generic Sims Call: the few that only change what's shown
        // 2 sets the Sim's action icon to the stack object (the queue shows
        // its own icons).
        if (ins.operands[0] == 2) return Step::True;
        // 27: the number of community lots, into temp 0.
        if (ins.operands[0] == 27 && community_lot_count) {
            me.temps[0] = static_cast<int16_t>(community_lot_count());
            return Step::True;
        }
        // 32, Get Outfits Information: how many the Sim in temp 3 (0: the
        // whole family's wardrobe) has of the kind in temp 0, into temp 1.
        if (ins.operands[0] == 32 && outfit_count && me.temps[3] > 0) {
            if (const auto n = outfit_count(me.temps[3], me.temps[0])) {
                me.temps[1] = static_cast<int16_t>(*n);
                return Step::True;
            }
        }
        if (ins.operands[0] == 40 && lot_transition) return lot_transition(me.id, me.temps[0]) ? Step::True : Step::False;
        if (ins.operands[0] == 35 && lot_zoning) { // Get Zoning Type: of the lot in temp 0, into temp 1
            me.temps[1] = 0;
            for (const auto& [lot, zoning] : lot_zoning()) {
                if (lot == me.temps[0]) me.temps[1] = zoning;
            }
            return Step::True;
        }
        switch (ins.operands[0]) {
        // How fast the game runs (a taxi slows it while it waits): the player's to set here.
        case 18: return stand_in(ins.opcode, Step::True);
        // Loading ahead (new ages, visitors, clothes, objects), footprints
        // made to match a pose, wants worked out again, the loading screen:
        // genie loads as it needs and has nothing to redo.
        case 24: case 29: case 30: case 31: case 33: case 39: case 51: return Step::True;
        // The camera, the money that floats up, zits, the puck, faces: shown
        // later; the scripts go on as though done.
        case 1: case 3: case 28: case 41: case 44: case 53: return stand_in(ins.opcode, Step::True);
        // "Is It Ok to Idle Here", "Can Change Footprint?": yes, for now.
        case 43: case 49: return stand_in(ins.opcode, Step::True);
        // Build and buy turned off and on again (a fire does, while it
        // burns): not locked yet. Stopped here, a fire never set itself up,
        // so it never burned out.
        case 10: case 11: return stand_in(ins.opcode, Step::True);
        default: break;
        }
        return unknown(std::format("\"{}\" ({}) not supported yet", m_library.text(0x7FE59FD0, 0xDC, ins.operands[0]), ins.operands[0]));
    case 0x00: { // Sleep: for the number of ticks in a parameter
        const int index = static_cast<int16_t>(ins.operand16(0));
        const auto ticks = at(f.args, index);
        Wait w;
        w.kind = WaitKind::Ticks;
        w.ticks = std::max(1, ticks.value_or(0) + 1);
        if (m_mode == Mode::Live) put(f.args, index, int16_t{-1});
        return wait(w);
    }
    case 0x19: { // Alter Budget
        // The amount (operands 1-3, scope and data); operand 4's flags:
        // 1 only asks whether it could, 2 it's income (else spent); operand
        // 6, the expense type (the game's "expense types": 3 food...).
        const auto amount = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        if (!amount) return Step::Unknown;
        const bool test_only = ins.operands[4] & 0x01, add = ins.operands[4] & 0x02;
        if (!test_only && m_mode != Mode::Live) return unknown("money only changes hands live");
        const auto ok = alter_budget ? alter_budget(*amount, add, test_only, ins.operands[6]) : std::nullopt;
        if (!ok) return unknown("the family's money isn't known");
        return truth(*ok);
    }
    case 0x11: { // Idle for Input: a tick at a time, until asked to stop
        if (m_mode == Mode::Live && m_thread->continued && (ins.operands[4] & 1)) {
            // Letting pushes in (operand 4), with a continuation pushed: the
            // Sim goes on with that, and this interaction ends here, the rest
            // of it not run. (A shop's Buy hands the Sim a basket and pushes
            // the register's Buy; what follows its idle, putting the basket
            // away, is for when the player cancels instead.)
            m_thread->handed_over = true;
            stack.clear();
            return Step::Pushed;
        }
        if (m_mode == Mode::Live && m_thread->interrupted) {
            // Tell the scripts why: the "notified out of idle" flag.
            constexpr int kFlags = 8;
            if (auto v = at(me.data, kFlags)) put(me.data, kFlags, static_cast<int16_t>(*v | 0x40));
            return Step::True;
        }
        Wait w;
        w.kind = WaitKind::Idle;
        w.ticks = 1;
        w.for_input = true;
        if (m_mode == Mode::Live && !(ins.operands[4] & 1)) {
            // For the ticks in a parameter, a tick at a time (asked to stop
            // in between, it stops then), counting the parameter down; at
            // -1 it's over (after a tick still, so a script that idles in
            // a loop doesn't spin).
            // (No such parameter: none, so a tick.)
            const auto left = at(f.args, ins.operands[0]);
            const int16_t now = static_cast<int16_t>(left.value_or(0) - 1);
            if (left) put(f.args, ins.operands[0], now);
            w.rerun = now >= 0;
        }
        return wait(w);
    }
    case 0x1B: // Go To Relative Position (to the stack object)
    case 0x2D: { // Go To Routing Slot (of the stack object)
        Wait w;
        w.kind = WaitKind::Route;
        w.object = f.stack_object;
        if (ins.opcode == 0x2D) {
            // The slot: a parameter's, a literal, or one of the game's
            // global slots (left to a spot by the object).
            const uint16_t scope = ins.operand16(2);
            const int16_t data = static_cast<int16_t>(ins.operand16(0));
            if (scope == 0) w.slot = get(source::Param, data, f, me).value_or(0);
            else if (scope == 1) w.slot = data;
            else if (scope == kLocalSlot || scope == kParamSlot) {
                w.slot = get(scope == kLocalSlot ? source::Local : source::Param, data, f, me).value_or(0);
                w.exact = true;
            }
            else if (scope == 2) {
                // The slots every object shares: beside it, a step away from
                // where a Sim is, somewhere near.
                const auto& shared = m_library.routing_slots(group_ids::GlobalBehavior, 0x64);
                if (data >= 0 && static_cast<size_t>(data) < shared.size()) w.spot = shared[static_cast<size_t>(data)];
                w.shared = w.spot.has_value();
            }
            if (w.slot >= 0) {
                if (const VmObject* o = m_objects(f.stack_object); o && !o->person) {
                    const auto& slots = m_library.routing_slots(o->private_group, o->definition[20]);
                    if (static_cast<size_t>(w.slot) < slots.size()) w.spot = slots[static_cast<size_t>(w.slot)];
                }
            }
        }
        return wait(w);
    }
    case 0x69: return animate(ins, f, me, false); // Animate Object
    case 0x6A: return animate(ins, f, me, true);  // Animate Sim
    case 0x1C: return run_tree_by_name(ins, stack, me);
    case 0x14: return run_functional_tree(ins, stack, me);
    case 0x0E: return find_best_object_for_function(ins, f, me);
    case 0x76: return array_operation(ins, f, me);
    case 0x7A: return on_timer(ins, f, me);
    case 0x0B: { // Get Distance To: from the stack object to me (or an object named), in tiles, into a temp
        int16_t other = me.id;
        if (ins.operands[2] & 1) {
            const auto id = get(ins.operands[3], static_cast<int16_t>(ins.operand16(4)), f, me);
            if (!id) return Step::Unknown;
            other = *id;
        }
        int levels = 0;
        const auto d = distance(f.stack_object, other, levels);
        if (!d) return unknown(std::format("where {} or {} is isn't known", f.stack_object, other));
        return put(me.temps, ins.operand16(0), static_cast<int16_t>(std::floor(*d) + 20 * levels)) ? Step::True : unknown("no such temp");
    }
    case 0x0C: { // Get Direction To: from me (or an object named) to the stack object, in eighths of a turn
        int16_t from = me.id;
        if (ins.operands[4] & 1) {
            const auto id = get(ins.operands[5], static_cast<int16_t>(ins.operand16(6)), f, me);
            if (!id) return Step::Unknown;
            from = *id;
        }
        const auto a = where ? where(from) : std::nullopt;
        const auto b = where ? where(f.stack_object) : std::nullopt;
        if (!a || !b) return unknown("where objects are isn't known");
        // The game's eighths go clockwise from north, which is -x here (east
        // is +y), as objects' saved directions (data 1) and their models agree.
        double dir = std::atan2(b->y - a->y, a->x - b->x);
        if (dir < 0) dir += 6.283185307179586;
        const int16_t eighths = static_cast<int16_t>(static_cast<int>(std::lround(dir / 3.141592653589793 * 4)) % 8);
        return set(static_cast<uint8_t>(ins.operand16(2)), static_cast<int16_t>(ins.operand16(0)), eighths, f, me) ? Step::True
                                                                                                         : unknown("can't store a direction");
    }
    case 0x1D: { // Set Motive Change: a need changes by so much an hour, up to a limit
        if (!me.motives_known) return Step::True;
        if (ins.operands[3] & 0x01) { // clear all: every change stops (the rest is unused)
            me.motive_changes = {};
            return Step::True;
        }
        const auto delta = get(ins.operands[0], static_cast<int16_t>(ins.operand16(4)), f, me);
        const auto limit = get(ins.operands[1], static_cast<int16_t>(ins.operand16(6)), f, me);
        if (!delta || !limit) return Step::Unknown;
        const size_t motive = ins.operands[2];
        if (motive >= me.motives.size()) return Step::True;
        if (ins.operands[3] & 0x02) { // once: a step now rather than a rate
            float& m = me.motives[motive];
            if ((*delta > 0 && m > *limit) || (*delta < 0 && m < *limit)) return Step::True;
            m += *delta;
            if ((*delta > 0 && m > *limit) || (*delta < 0 && m < *limit)) m = *limit;
            m = std::clamp(m, -100.0f, 100.0f);
            return Step::True;
        }
        me.motive_changes[motive] = {static_cast<float>(*delta), static_cast<float>(*limit), *delta != 0};
        return Step::True;
    }
    case 0x2A: { // Create New Object Instance: the new object becomes the stack object
        uint32_t guid = 0;
        for (int i = 0; i < 4; ++i) guid |= static_cast<uint32_t>(ins.operands[static_cast<size_t>(i)]) << (8 * i);
        if (m_mode != Mode::Live) return unknown("making objects only happens live");
        // An object costs far more to make than an instruction to run: a
        // script looping over one without waiting froze the game for the
        // instructions a live thread may run, thousands of objects.
        constexpr size_t kObjectCost = 250;
        m_steps += kObjectCost;
        // Flag 0x40: what the inventory token just found stands for, not the
        // GUID given, which is a developer's test object ("Townies Found!",
        // it told whoever came home from shopping). Such objects aren't made
        // here: the groceries are brought home by lot_residents.
        if (ins.operands[5] & 0x40) return Step::False;
        if (guid == 0 && (ins.operands[5] & 0x04)) {
            // No GUID, and flag 0x04: the Sim of the neighbor in the stack
            // object ("NPC - Create Out Of World": the townie picked to
            // be a shop's clerk), made out of sight for the scripts to place.
            if (!create_neighbor) return unknown("can't bring a neighbor onto the lot");
            const auto sim = create_neighbor(f.stack_object);
            if (!sim) return Step::False;
            if (!std::binary_search(object_ids.begin(), object_ids.end(), *sim)) object_ids.insert(std::upper_bound(object_ids.begin(), object_ids.end(), *sim), *sim);
            f.stack_object = *sim;
            return Step::True;
        }
        const auto id = create_object ? create_object(guid, f.stack_object ? f.stack_object : me.id) : std::nullopt;
        if (!id) return unknown(std::format("can't make object {:08X}", guid));
        object_ids.insert(std::upper_bound(object_ids.begin(), object_ids.end(), *id), *id);
        // Where it starts: by me, by the stack object or another, in my
        // hand, on the stack object, or out of the world.
        const int16_t before = f.stack_object;
        f.stack_object = *id;
        if (place_object) {
            Put how = Put::Away;
            int16_t ref = me.id;
            int slot = 0;
            switch (ins.operands[4]) {
            case 0: how = Put::InFront; break;         // in front of me
            case 1: case 5: how = Put::At; break;      // on top of me, underneath me
            case 2: how = Put::Held; break;            // in my hand
            case 3: how = Put::InFront; ref = before; break; // in front of the stack object
            case 4: how = Put::OnSlot; ref = before; slot = ins.operands[9]; break; // in a slot (operand 9) of the stack object
            case 6: how = Put::Away; break;            // out of the world
            case 7: how = Put::At; ref = at(f.args, 0).value_or(me.id); break; // below the object in parameter 0
            case 8: how = Put::At; ref = at(f.locals, ins.operands[6]).value_or(me.id); break; // below the object in a local
            case 9: how = Put::InFront; break;         // next to me (in a direction)
            case 10:                                   // in a slot (operand 9) of the object in temp 0
                how = Put::OnSlot;
                ref = at(me.temps, 0).value_or(int16_t{0});
                slot = ins.operands[9];
                break;
            default: how = Put::Near; break;
            }
            if (how == Put::Held) contain(*id, ref ? ref : me.id, 0);
            // Into a slot (a Sim's other hand: juggling's second cup), as
            // Snap Into puts it there.
            if (how == Put::OnSlot && ref && snap_object) {
                contain(*id, ref, slot);
                snap_object(*id, ref, slot);
            } else if (how == Put::OnSlot && ref) {
                contain(*id, ref, slot);
            }
            if (!(how == Put::OnSlot && ref && snap_object) && !place_object(*id, how, ref ? ref : me.id) && how != Put::Away) {
                contain(*id, 0, -1);
                if (remove_object) remove_object(*id);
                object_ids.erase(std::remove(object_ids.begin(), object_ids.end(), *id), object_ids.end());
                f.stack_object = before;
                return Step::False;
            }
        }
        run_init(*id);
        // Put down on the ground (at me, or below an object) where one of its
        // kind lies already, and its Init says it can't share its place: not
        // made. A flame burning on a tile leaves its ashes there once,
        // however often it asks.
        if (const uint8_t by = ins.operands[4]; (by == 5 || by == 7 || by == 8) && is_place_taken(*id)) {
            take_away(*id);
            f.stack_object = before;
            return Step::False;
        }
        // Flag 0x10: its main starts with my temp 0 as its parameter (a
        // stereo's dance is told whose it is, and goes away when it's nobody's).
        if (ins.operands[5] & 0x10) m_main_args[*id] = me.temps[0];
        start_made(*id);
        return Step::True;
    }
    case 0x10: { // Find Location For: the stack object, around me (or an object in a local)
        if (m_mode != Mode::Live || !place_object) return m_mode == Mode::Check ? unknown("placing objects only happens live") : Step::True;
        const uint8_t mode = ins.operands[0], flags = ins.operands[2];
        int16_t object = f.stack_object, ref = me.id;
        if (flags & 1) ref = at(f.locals, ins.operands[1]).value_or(me.id);
        if (flags & 8) {
            // Flag 0x08: the object (operands 4-6) and what it's placed by
            // (7-9) are read where they say, not taken as the stack object
            // and me. A sink's "Snap Dish Out Of World" puts away the dish
            // in the Sim's hand (a local), not the sink it runs as.
            const auto which = get(ins.operands[4], static_cast<int16_t>(ins.operands[5] | ins.operands[6] << 8), f, me);
            const auto by = get(ins.operands[7], static_cast<int16_t>(ins.operands[8] | ins.operands[9] << 8), f, me);
            if (!which || !by) return Step::Unknown;
            object = *which;
            ref = *by ? *by : me.id;
        }
        if (!object) return Step::False;
        contain(object, 0, -1);
        if (mode == 1) return place_object(object, Put::Away, ref) ? Step::True : Step::False;
        if (mode == 3) return place_object(object, Put::At, ref) ? Step::True : Step::False; // at it, facing its way
        if (!place_object(object, Put::Near, ref)) return Step::False;
        // Mode 7: a routing slot (operands 10-11) of the object it's placed
        // by. A register puts the cashier it hires behind its counter.
        if (const VmObject* sim = m_objects(object); mode == 7 && snap_sim && sim && sim->person) {
            const VmObject* by = m_objects(ref);
            if (by && !by->person) {
                const auto& slots = m_library.routing_slots(by->private_group, by->definition[20]);
                if (const size_t which = ins.operand16(10); which < slots.size()) snap_sim(object, ref, SnapTo::RoutingSlot, slots[which]);
            }
        }
        return Step::True;
    }
    case 0x74: { // Reach/Put: take an object into my hand (mode 0, operand 10), or put what I hold into a slot (temp 0) of one
        if (m_mode != Mode::Live) return m_mode == Mode::Check ? unknown("reaching only happens live") : Step::True;
        if (ins.operands[10] == 2) {
            // Mode 2 drops what I hold on the floor by me ("Drop Trash",
            // "Place on Ground", a book put down where there's no surface
            // free: "Read - Put Book Down" after "Route - Drop Location").
            int16_t held = at(me.slot_contents, 0).value_or(int16_t{0});
            if (!held) held = at(me.slot_contents, 1).value_or(int16_t{0});
            if (!held) return Step::False;
            contain(held, 0, -1);
            if (place_object && !place_object(held, Put::Near, me.id)) return Step::False;
            return Step::True;
        }
        const auto target = get(ins.operands[3], static_cast<int16_t>(ins.operands[4] | ins.operands[5] << 8), f, me);
        if (!target || !*target) return Step::False;
        const bool put = ins.operands[10] != 0;
        // Into the slot in temp 0 with flag 0x01 of operand 9, else the one
        // operand 6 says: a wall phone's handset is hung in its slot 0,
        // whatever temp 0 was left with (it floated beside the phone).
        const int slot = !put ? 0 : (ins.operands[9] & 0x01) ? std::max<int>(0, me.temps[0]) : ins.operands[6];
        if (!put) {
            const VmObject* o = m_objects(*target);
            if (!o || o->person) return Step::False;
        } else if (!at(me.slot_contents, 0).value_or(int16_t{0}) && !at(me.slot_contents, 1).value_or(int16_t{0})) {
            return Step::False;
        }
        // Its own animation (flag 0x08 of operand 9), from the object's
        // "Reach Anims" list (0x92): the takes first, the puts from entry 8,
        // which way by the low three bits of operand 15 (a chess piece taken
        // from or put on its square by the board's side the Sim reaches to;
        // the scripts set bit 3 for some takes too, which would play a put);
        // past those sixteen, the entry itself (a child's own at a counter,
        // 18 and 19: "c2o-Counter-put", for which it steps on a stool).
        // The Sim plays it, and the take or put happens at its "event=0"
        // (the hand at the piece), not as it starts.
        if ((ins.operands[9] & 0x08) && m_thread && !m_thread->stack.empty() && me.person) {
            const uint16_t entry = ins.operands[15] >= 16 ? ins.operands[15] : static_cast<uint16_t>((ins.operands[15] & 7) + (put ? 8 : 0));
            std::string name;
            for (uint32_t g : {f.private_group, f.group, f.semi_group}) {
                if (!g) continue;
                name = animation_entry(m_names ? m_names(g, 0x92, entry) : m_library.text(g, 0x92, entry));
                name = name.substr(0, name.find(','));
                if (!name.empty()) break;
            }
            if (!name.empty()) {
                ++m_thread->animations;
                Wait w;
                w.kind = WaitKind::Animate;
                w.animation.sim_animation = name;
                w.animation.ik_object = f.stack_object;
                // Its hand reaches for what it takes, or for the slot it puts it in.
                w.animation.ik_jig = *target;
                w.animation.ik_jig_slot = put ? slot : -1;
                // Its other events ("show stepstool") are for the script
                // beside it named for them, which no script calls.
                for (uint32_t g : {f.private_group, f.semi_group}) {
                    if (g && !w.event_tree) w.event_tree = m_library.find_by_name(g, "CT - Reach - Events");
                }
                w.reach_pending = true;
                w.reach_put = put;
                w.reach_target = *target;
                w.reach_slot = slot;
                return wait(std::move(w));
            }
        }
        if (!reach(me, *target, put, slot)) return Step::False;
        return !put && me.person && m_mode == Mode::Live && push_carry(stack, *target) ? Step::Pushed : Step::True;
    }
    case 0x0D: { // Push Interaction: onto the stack object (a Sim), an interaction (0) of the object in a local or parameter (1)
        if (m_mode != Mode::Live) return m_mode == Mode::Check ? unknown("pushing interactions only happens live") : Step::True;
        const uint8_t where = ins.operands[1];
        // Flag 0x02: the object's id is in a local, otherwise in a parameter.
        const auto object = (ins.operands[3] & 0x02) ? at(f.locals, where) : at(f.args, where);
        if (!object || !push_interaction) return unknown("can't push the interaction");
        // Which interaction: operand 0, or (flag 0x10) one held where
        // operands 5-7 say (a bookcase's Study picks the book's Cooking,
        // Mechanical or Cleaning so).
        int interaction = ins.operands[0];
        if (ins.operands[3] & 0x10) {
            const auto held = get(ins.operands[5], static_cast<int16_t>(ins.operand16(6)), f, me);
            if (!held) return Step::Unknown;
            interaction = *held;
        }
        // (Operand 2, its priority: 0 this interaction's, 1 the highest, as a
        // taxi's Get Out has. Either way it goes before the rest of this one.)
        const bool own = ins.operands[2] == 0;
        const bool continuation = ins.operands[2] <= 1 && me.person && f.stack_object == me.id;
        // What its script is given (operand 14): this one's own parameters
        // (0x01: the meal picked at a toaster oven, for the fridge's "Have
        // Meal"), or temps 4 to 7 (0x04: whose grave to mourn at).
        std::vector<int16_t> args;
        if (ins.operands[14] & 0x01) args = f.args;
        else if (ins.operands[14] & 0x04) args.assign(me.temps.begin() + 4, me.temps.begin() + 8);
        if (!push_interaction(f.stack_object, *object, interaction, continuation, args)) return Step::False;
        // Flag 0x08: this interaction hands over to it at its next idle (a
        // shop's Buy to the register's). Without it, it waits and then goes
        // on (leaving the lot, once the Sim is in the taxi).
        if (continuation && own && (ins.operands[3] & 0x08) && m_thread && m_mode == Mode::Live) m_thread->continued = true;
        return Step::True;
    }
    case 0x71: { // Snap Into: an object (three bytes from 0) into a slot (6, or a temp) of another (from 3)
        if (m_mode != Mode::Live) return Step::True;
        const auto what = get(ins.operands[0], static_cast<int16_t>(ins.operands[1] | ins.operands[2] << 8), f, me);
        const auto into = get(ins.operands[3], static_cast<int16_t>(ins.operands[4] | ins.operands[5] << 8), f, me);
        if (!what || !into) return Step::True;
        const VmObject* o = m_objects(*what);
        if (!o || *what == *into) return Step::True;
        // The slot: operand 6 itself, or (flag 0x01 of operand 9) the one in
        // temp 0, whatever operand 6 holds. A chess piece goes to the square
        // in temp 0 (the board's slot n is square n); a Sim gets into the
        // car seat in temp 0, where operand 6 is 1.
        int slot = ins.operands[6];
        if (ins.operands[9] & 0x01) slot = at(me.temps, 0).value_or(int16_t{0});
        // Flag 0x02 only asks whether it would fit: a car's seat is checked
        // before the Sim's get-in plays from beside the door, and the Sim
        // is snapped into it afterwards.
        if (ins.operands[9] & 0x02) {
            const VmObject* holder = m_objects(*into);
            const int16_t there = holder && slot >= 0 ? at(holder->slot_contents, slot).value_or(int16_t{0}) : int16_t{0};
            return there == 0 || there == *what ? Step::True : Step::False;
        }
        if (o->person) {
            // A Sim into a seat: its logical place moves there, and the
            // get-in it plays next is played from there.
            const VmObject* holder = m_objects(*into);
            if (!holder || holder->person || !snap_sim_into) return Step::True;
            if (!snap_sim_into(*what, *into, slot)) return Step::False;
            contain(*what, *into, slot);
            return Step::True;
        }
        contain(*what, *into, slot);
        if (snap_object) snap_object(*what, *into, slot);
        return Step::True;
    }
    case 0x6D: { // Change Material: of the object operands 5-7 name
        // Entry operands 0-1 of the object's "Material Names" (0x88) on its
        // meshes of entry operands 3-4 of its "Group Mesh Names" (0x87;
        // 0xFFFF for all): a chess piece made black or white, a lamp's
        // shade lit or not.
        if (m_mode != Mode::Live || !change_material) return Step::True;
        const auto id = get(ins.operands[5], static_cast<int16_t>(ins.operands[6] | ins.operands[7] << 8), f, me);
        const VmObject* o = id ? m_objects(*id) : nullptr;
        if (!o || !o->private_group) return Step::True;
        // Flag 8: the look is another object's, the one operands 8-10 name:
        // a TV shows the picture of the channel it's on, a computer the
        // game being played. Read from the TV's own, its screen showed the
        // eight pictures of an old commercial side by side.
        const VmObject* from = o;
        if (ins.operands[2] & 0x08) {
            const auto other = get(ins.operands[8], static_cast<int16_t>(ins.operands[9] | ins.operands[10] << 8), f, me);
            from = other ? m_objects(*other) : nullptr;
            if (!from || !from->private_group) return Step::True;
        }
        // Flags 0x10, 0x20: which entry is in temp 0, which mesh in temp 1.
        const uint16_t look = (ins.operands[2] & 0x10) ? static_cast<uint16_t>(me.temps[0]) : ins.operand16(0);
        const uint16_t mesh = (ins.operands[2] & 0x20) ? static_cast<uint16_t>(me.temps[1]) : ins.operand16(3);
        // Flag 4: the name is in the table of the script's own group, such
        // as the sinks' shared one ("sink_soapyWater_filling" while washing
        // up). Read from the object's, a sink's water got its clean basin
        // texture, dark and pale patches over the dishes.
        std::string material;
        if (ins.operands[2] & 0x04) material = m_library.text(f.group, 0x88, look);
        if (material.empty()) material = m_library.text(from->private_group, 0x88, look);
        if (material.empty()) return Step::True;
        std::string part;
        if (mesh != 0xFFFF) {
            // (Flag 0x80: the mesh's name is in the script's own group's table.)
            if (ins.operands[2] & 0x80) part = m_library.text(f.group, 0x87, mesh);
            if (part.empty()) part = m_library.text(o->private_group, 0x87, mesh);
            if (part.empty()) return Step::True;
            for (char& ch : part) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        change_material(*id, material, part);
        return Step::True;
    }
    case 0x12: { // Remove Object Instance: me (0) or the stack object (1)
        if (m_mode != Mode::Live) return Step::True;
        const int16_t target = ins.operand16(0) == 0 ? me.id : f.stack_object;
        if (target == me.id) {
            // Itself: once its script stops (finish_removals). Left, every
            // flame of a fire stayed when it burned out, and the fire kept
            // lighting the same tiles again, hundreds of flames deep.
            if (!me.person && std::find(removing_self.begin(), removing_self.end(), me.id) == removing_self.end()) removing_self.push_back(me.id);
            return Step::True;
        }
        take_away(target);
        return Step::True;
    }
    case 0x32: { // Add/Change the Action String: an entry the check offers, about the stack object
        if (m_mode == Mode::Check && ins.operands[4] > 0) {
            const VmObject* about = m_objects(f.stack_object);
            const uint16_t table = ins.operand16(0) ? ins.operand16(0) : 0x12E;
            // The text belongs with the script that offers it (a phone's
            // shared menu script holds "Call.../Transportation", where the
            // stack object is a count, not the thing called about); then
            // the stack object's, the object's own and its kind's. Unless
            // it says whose: with 0x04 in operand 2 the global scripts' (a
            // sofa's "Sit", where its own list has "Snuggle" in that
            // place), with 0x08 its kind's. A script that serves many kinds
            // of thing, run for one of them, takes that one's own list first
            // where it says neither, nor 0x01: every food's menu comes from
            // one script, whose own list has "Clean Up" where juice has
            // "Have a Snack.../Juice".
            std::string name;
            const uint32_t asked = (ins.operands[2] & 0x04) ? group_ids::GlobalBehavior : (ins.operands[2] & 0x08) ? f.semi_group : (ins.operands[2] & 0x0D) == 0 ? f.private_group : 0u;
            for (uint32_t group : {asked, f.group, about ? about->private_group : 0u, f.private_group, f.semi_group}) {
                if (group && (name = m_library.text(group, table, static_cast<uint16_t>(ins.operands[4] - 1))).size()) break;
            }
            if (!name.empty()) {
                ActionString a;
                a.name = std::move(name);
                a.args = {f.stack_object, me.temps[0], me.temps[1], me.temps[2]};
                a.locals = f.locals;
                a.private_group = f.private_group;
                action_strings.push_back(std::move(a));
            }
        }
        return Step::True;
    }
    // Things that only show, sound or tidy up, done as far as scripts can tell.
    case 0x0F: // Break Point
    case 0x07: // Refresh
    case 0x22: // UI Effect
    case 0x23: // Camera Control
    case 0x30: // Stop All Sounds
    case 0x6B: // Animate Overlay
    case 0x6C: { // Animate Stop
        // A Sim's overlay: the entry (operand 0) of the Sim's text list
        // (operand 9 of an overlay, 6 of a stop: 0x81 adults, 0x82
        // children) in the running script's groups. An object's (0x86) is
        // played by Animate Object as well.
        // Whose: the Sim named (operands 6-8 of an overlay, 3-5 of a stop),
        // most often the one running the script. A taxi's own script has the
        // driver it brought sit at the wheel.
        VmObject* whose = nullptr;
        if ((ins.opcode == 0x6B || ins.opcode == 0x6C) && m_mode == Mode::Live) {
            const size_t who = ins.opcode == 0x6B ? 6 : 3;
            const auto named = get(ins.operands[who], static_cast<int16_t>(ins.operand16(who + 1)), f, me);
            whose = named && *named > 0 ? m_objects(*named) : nullptr;
            // (An object named is meant: bitten, a pastry's own animations
            // stop, and not the breathing of the Sim eating it.)
            if (!whose && me.person) whose = &me;
        }
        const uint16_t table = ins.opcode == 0x6B ? ins.operands[9] : ins.operands[6];
        // (With flag 0x04 in operand 2, operand 0 is the parameter the entry
        // is in: the idle of a waiting Sim, picked among a list's.)
        uint16_t entry = ins.operand16(0);
        if (ins.operands[2] & 0x04) entry = static_cast<uint16_t>(at(f.args, entry).value_or(0));
        std::string name;
        if (whose && whose->person && table != kObjectAnimations && !(table >= 0x190 && table <= 0x193)) {
            // (A stop's operand 8 says whose list it is; an overlay has none:
            // the object's own comes first.)
            name = sim_animation_entry(table, entry, ins.opcode == 0x6C ? ins.operands[8] : uint8_t{0}, f, *whose,
                other_sim(*whose, f, me)).first;
        }
        if (ins.opcode == 0x6B && !name.empty()) {
            auto& events = m_overlay_events[whose->id];
            std::erase_if(events, [&](const OverlayEvents& e) { return e.name == name; });
            if (ins.operand16(4)) {
                OverlayEvents o;
                o.animation = entry;
                o.table = table;
                o.tree = ins.operand16(4);
                o.name = name;
                o.private_group = f.private_group;
                o.semi_group = f.semi_group;
                o.stack_object = f.stack_object;
                events.push_back(std::move(o));
            }
            // Operand 2: 0x01 left for right (a plate carried in the left
            // hand), 0x20 looping. Its priority is operand 11, or in newer
            // scripts, which leave that 0xFF, operand 12.
            const int priority = ins.operands[11] != 0xFF ? ins.operands[11] : ins.operands[12];
            if (overlay) overlay(whose->id, {name, (ins.operands[2] & 0x01) != 0, (ins.operands[2] & 0x20) != 0, priority});
        }
        if (ins.opcode == 0x6C && whose && whose->person) {
            // Which (operand 7): 1 all overlays, 3 every animation, else the
            // one named (operands 0-1, list at 6). One with an events script
            // hears it ended.
            const bool all = ins.operands[7] == 1 || ins.operands[7] == 3;
            if (stop_overlay && (all || !name.empty())) stop_overlay(whose->id, all ? std::string() : name);
            if (const auto it = m_overlay_events.find(whose->id); it != m_overlay_events.end()) {
                std::vector<OverlayEvents> ended;
                std::erase_if(it->second, [&](const OverlayEvents& e) {
                    if (!all && (e.animation != entry || e.table != table)) return false;
                    ended.push_back(e);
                    return true;
                });
                for (const OverlayEvents& e : ended) end_overlay(*whose, e, true);
            }
        }
        // An object's overlay: from the object list (0x86), on the object at
        // operands 6 and 7 (the cup in the Sim's hand); the game lays it over
        // what the object plays.
        if (ins.opcode == 0x6B && m_mode == Mode::Live && object_overlay && ins.operands[9] == 0x86) {
            const uint16_t table = 0x86;
            const auto object = get(ins.operands[6], static_cast<int16_t>(ins.operands[7]), f, me);
            const VmObject* o = object && *object > 0 ? m_objects(*object) : nullptr;
            if (o && !o->person) {
                std::string name;
                for (uint32_t g : {o->private_group, f.private_group, f.semi_group, f.group, o->semi_group}) {
                    if (g && !(name = m_library.text(g, table, entry)).empty() && name != ".") break;
                }
                name = animation_entry(name);
                if (!name.empty() && name != "." && name != "-") object_overlay(o->id, name);
            }
        }
        return Step::True;
    }
    case 0x79: { // Change Outfit
        // Operands: where the outfit's number is (1-3: a source and its
        // index, often the Sim's person data 8, the outfit it's to wear) and
        // the Sim (9-11). The clothes may be an outfit object's, a job's
        // uniform: its GUID is in temps 0 and 1 (flag 0x40 of operand 0) or
        // in operands 4-7 (flag 2). The rest picks among a kind's outfits
        // (shopping, planning), which isn't done.
        if (m_mode != Mode::Live || !outfit) return Step::True;
        const auto value = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        const auto sim = get(ins.operands[9], static_cast<int16_t>(ins.operand16(10)), f, me);
        uint32_t uniform = 0;
        if (ins.operands[0] & 0x40) uniform = static_cast<uint32_t>(static_cast<uint16_t>(me.temps[1])) << 16 | static_cast<uint16_t>(me.temps[0]);
        else if (ins.operands[0] & 0x02) uniform = static_cast<uint32_t>(ins.operand16(6)) << 16 | ins.operand16(4);
        if (value && sim && *sim > 0) outfit(*sim, *value, uniform);
        return Step::True;
    }
    case 0x17: { // Play / Stop Sound Event
        // Operands: the sound (0-1: an entry of the script's own group's
        // "Sound ID Table", 0x4132, counted from 20000 or from 0) and how
        // (4: 0x40 stops it, else it plays). A piano's music, a stove's sizzle.
        if (m_mode != Mode::Live || !sound) return Step::True;
        const uint16_t id = ins.operand16(0);
        uint16_t index = id >= 20000 ? static_cast<uint16_t>(id - 20000) : id;
        // A stereo's music: no sound of its own (0 or below), but the entry
        // a variable has (operands 6-8), the station the stereo is on.
        if (static_cast<int16_t>(id) <= 0 && ins.operands[6]) {
            const auto station = get(ins.operands[6], static_cast<int16_t>(ins.operands[7] | ins.operands[8] << 8), f, me);
            if (!station || *station < 0) return Step::True;
            index = static_cast<uint16_t>(*station);
        }
        // Flag 2: it plays on the stack object, else on the one whose script this is.
        const int16_t on = (ins.operands[4] & 0x02) && f.stack_object ? f.stack_object : me.id;
        std::string name;
        for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
            if (g && !(name = m_library.text(g, 0x4132, index)).empty()) break;
        }
        if (!name.empty()) sound(on, !(ins.operands[4] & 0x40), name, me.id);
        return Step::True;
    }
    case 0x70: { // Effect Stop/Start
        // Operands: how (0 start, 2 stop, 4 stop whatever plays at the bone;
        // 0x0E with no effect: stop all on it), the object (a source and its
        // index), the effect (its index in the "Effects" list, 0x8F, of the
        // script's groups; with flag 0x08 in operand 10, that index is in
        // temp 0), and the bone (an index in the object's "Object bones"
        // list, 0x90).
        if (m_mode != Mode::Live || !effect) return Step::True;
        const uint8_t how = ins.operands[0];
        const auto object = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        if (!object || !*object) return Step::True;
        std::string bone;
        if (const VmObject* o = m_objects(*object)) {
            if (o->private_group) bone = m_library.text(o->private_group, 0x90, ins.operands[6]);
            // (Sims made by the player have no list of their own: the one
            // every Sim the game brings has. A thought is over the head.)
            constexpr const char* kSimBones[] = {"r_hand_grip", "l_hand_grip", "plumbbob_grip", "glasses_grip", "hat_grip",
                "r_earring_grip", "l_earring_grip", "neck_grip", "r_bracelet_grip", "l_bracelet_grip", "r_ankle_grip", "l_ankle_grip",
                "r_ring_grip", "l_ring_grip", "spine2", "pelvis", "root_grip"};
            if (bone.empty() && o->person && ins.operands[6] < std::size(kSimBones)) bone = kSimBones[ins.operands[6]];
        }
        if (how == 4) {
            // (With no bone named, all on it: spoiled food taken off a
            // counter left its flies there for good.)
            effect(*object, false, "", bone, {});
            return Step::True;
        }
        const uint16_t index = (ins.operands[10] & 0x08) ? static_cast<uint16_t>(me.temps[0]) : ins.operand16(4);
        if (index == 0xFFFF) {
            if (how == 0x0E) effect(*object, false, "", "", {});
            return Step::True;
        }
        if (how != 0 && how != 2) return Step::True;
        std::string name;
        for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
            if (g && !(name = m_library.text(g, 0x8F, index)).empty()) break;
        }
        if (name.empty()) return Step::True;
        // Flags in operand 10: 0x20 has the bubble's picture (a source and
        // its index in operands 12 to 14), 0x80 how long it shows, in temp 3.
        EffectShow show;
        if (ins.operands[10] & 0x20) {
            show.picture = get(ins.operands[12], static_cast<int16_t>(ins.operand16(13)), f, me).value_or(int16_t{-1});
        }
        if ((ins.operands[10] & 0x80) && me.temps[3] > 0) show.ticks = me.temps[3];
        effect(*object, how == 0, name, bone, show);
        return Step::True;
    }
    case 0x6E: // Look At
    case 0x72: // Assign Locomotion Animations
    case 0x73: // Debug
    case 0x77: // Message
    case 0x7B: // Cinematic
        return Step::True;
    case 0x7C: { // Want Satisfy: a want or fear of a Sim happened (live only)
        // Operands: the Sim it happened to (a source and its index), the
        // want's GUID, the Sim or object it was about, a number, and how
        // (0 counts it; the others only set a Sim's wants up).
        if (m_mode != Mode::Live || !want_satisfy) return Step::True;
        auto value = [&](size_t at) {
            const auto v = get(ins.operands[at], static_cast<int16_t>(ins.operands[at + 1] | ins.operands[at + 2] << 8), f, me);
            return v.value_or(int16_t{0});
        };
        const uint32_t want = static_cast<uint32_t>(ins.operands[3]) | static_cast<uint32_t>(ins.operands[4]) << 8 |
            static_cast<uint32_t>(ins.operands[5]) << 16 | static_cast<uint32_t>(ins.operands[6]) << 24;
        want_satisfy(value(0), want, value(7), value(10), ins.operands[13]);
        return Step::True;
    }
    case 0x03: // Find Best Interaction
    case 0x13: // Make New Character
    case 0x1E: // Gosub Found Action
        return stand_in(ins.opcode, Step::False);
    case 0x33: return manage_inventory(ins, f, me);
    case 0x24: { // Dialog: text notifications go to the tray; other dialogs aren't shown yet, their first button is taken
        if (m_mode != Mode::Live) return stand_in(ins.opcode, Step::False);
        if (const uint8_t kind = ins.operands[5]; notify && (kind == 0x08 || kind == 0x09 || kind == 0x0A || kind == 0x1C)) {
            // Operands: the message (byte 2, or bytes 13-14 in newer
            // scripts; with flag 0x02 in byte 8, the index is in temp 0), the
            // strings' scope (byte 8: 0x01 semi-global, 0x40 global, else the
            // object's own), the TNS style (12), priority (9), timeout (10),
            // and the temp that holds the notification's id (byte 7, bits 4-6).
            Notification n;
            n.kind = kind == 0x08 ? Notification::Kind::Show
                : kind == 0x09    ? Notification::Kind::Stop
                : kind == 0x0A    ? Notification::Kind::Modify
                                  : Notification::Kind::Append;
            const int temp = (ins.operands[7] >> 4) & 7;
            const uint8_t flags = ins.operands[8];
            n.style = ins.operands[12];
            n.priority = ins.operands[9];
            n.timeout = ins.operands[10];
            n.me = me.id;
            n.stack_object = f.stack_object;
            n.private_group = f.private_group;
            n.semi_group = f.semi_group;
            n.locals = f.locals;
            n.args = f.args;
            n.temps = me.temps;
            if (n.kind != Notification::Kind::Show) n.id = me.temps[static_cast<size_t>(temp)];
            if (n.kind != Notification::Kind::Stop) {
                int message = ins.version > 0 ? ins.operand16(13) : ins.operands[2];
                if (flags & 0x02) message = me.temps[0] + 1;
                const uint32_t group = (flags & 0x01) ? f.semi_group : (flags & 0x40) ? group_ids::GlobalBehavior : f.private_group;
                if (message > 0) n.text = m_library.text(group, 0x12D, static_cast<uint16_t>(message - 1));
            }
            const int id = notify(n);
            if (n.kind == Notification::Kind::Show) put(me.temps, temp, static_cast<int16_t>(id));
            return Step::True;
        }
        if (const uint8_t kind = ins.operands[5]; kind <= 2) {
            // A message with an OK (0), Yes and No (1) or Yes, No and Cancel
            // (2). Operands: the message as above, what the buttons say (3,
            // 4 and 0) and the title (6), all by number from 1. True for Yes;
            // of three, No leaves 0 in a temp (byte 7, bits 4-6), Cancel 1.
            const int temp = (ins.operands[7] >> 4) & 7;
            if (kind == 2) put(me.temps, temp, int16_t{0});
            // Where there's nobody to ask, the first is taken.
            if (!asks_player || !asks_player(me.id)) return stand_in(ins.opcode, Step::True);
            const uint8_t flags = ins.operands[8];
            const uint32_t group = (flags & 0x01) ? f.semi_group : (flags & 0x40) ? group_ids::GlobalBehavior : f.private_group;
            const auto text = [&](int number, const char* otherwise) {
                std::string s = number > 0 ? m_library.text(group, 0x12D, static_cast<uint16_t>(number - 1)) : std::string{};
                return s.empty() ? std::string(otherwise) : s;
            };
            int message = ins.version > 0 ? ins.operand16(13) : ins.operands[2];
            if (message <= 0 && (flags & 0x02)) message = me.temps[0] + 1;
            Notification n;
            n.text = text(message, "");
            if (n.text.empty()) return stand_in(ins.opcode, Step::True);
            n.me = me.id;
            n.stack_object = f.stack_object;
            n.private_group = f.private_group;
            n.semi_group = f.semi_group;
            n.locals = f.locals;
            n.args = f.args;
            n.temps = me.temps;
            Wait w;
            w.kind = WaitKind::Question;
            w.question = std::make_shared<const Notification>(std::move(n));
            w.title = text(ins.operands[6], "");
            if (kind == 0) w.buttons = {text(ins.operands[3], "OK")};
            else w.buttons = {text(ins.operands[3], "Yes"), text(ins.operands[4], "No")};
            if (kind == 2) w.buttons.push_back(text(ins.operands[0], "Cancel")), w.answer_temp = temp;
            return wait(w);
        }
        if (ins.operands[5] == 0x0E) {
            // The food selection dialog (a shop's groceries): four locals
            // from the one operand 6 names, the food the family has and
            // what it costs, then the fridges' room; the units to buy come
            // back in temp 0 (priced as they are); false when cancelled.
            // Where there's nobody to ask, what fills the fridges is bought.
            const int first = ins.operands[6];
            const auto have = genie::at(f.locals, static_cast<int>(first)), room = genie::at(f.locals, static_cast<int>(first) + 3);
            if (!have || !room) return unknown("the food dialog's amounts aren't there");
            put(me.temps, 0, static_cast<int16_t>(std::max(0, *room - *have)));
            if (m_mode != Mode::Live || !asks_player || !asks_player(me.id)) return stand_in(ins.opcode, Step::True);
            Wait w;
            w.kind = WaitKind::Food;
            w.food = {*have, genie::at(f.locals, first + 1).value_or(0), genie::at(f.locals, first + 2).value_or(0), *room};
            return wait(w);
        }
        return stand_in(ins.opcode, Step::True);
    }
    case 0x6F: { // Change Light
        // The object at operands 2-4, over the ticks at 5-6 (temp 1 with
        // flag 0x01 in operand 1) to the level at 7 (temp 0 with 0x02).
        const auto object = get(ins.operands[2], static_cast<int16_t>(ins.operand16(3)), f, me);
        if (!object) return Step::Unknown;
        if (m_mode != Mode::Live || !change_light) return Step::True;
        const uint8_t flags = ins.operands[1];
        const int level = flags & 0x02 ? me.temps[0] : ins.operands[7];
        const int ticks = flags & 0x01 ? me.temps[1] : ins.operand16(5);
        change_light(*object, std::clamp(level, 0, 100), std::max(0, ticks));
        return Step::True;
    }
    default: return unknown("not supported yet");
    }
}

std::optional<float> SimAntics::distance(int16_t a, int16_t b, int& levels)
{
    const auto pa = where ? where(a) : std::nullopt;
    const auto pb = where ? where(b) : std::nullopt;
    if (!pa || !pb) return std::nullopt;
    levels = std::abs(pa->level - pb->level);
    return std::hypot(pa->x - pb->x, pa->y - pb->y);
}

std::string animation_entry(std::string_view entry)
{
    std::string out;
    for (size_t at = 0; at <= entry.size();) {
        const size_t end = std::min(entry.find(',', at), entry.size());
        std::string_view one = entry.substr(at, end - at);
        one = one.substr(0, one.find('('));
        while (!one.empty() && one.front() == ' ') one.remove_prefix(1);
        while (!one.empty() && one.back() == ' ') one.remove_suffix(1);
        if (!one.empty()) {
            if (!out.empty()) out += ',';
            out += one;
        }
        at = end + 1;
    }
    return out;
}

bool SimAntics::there(const std::string& name) const
{
    // (Several at once, "a,b", are each looked for as they're played.)
    return !animation_exists || name.find(',') != std::string::npos || animation_exists(name);
}

std::vector<uint32_t> SimAntics::list_groups(uint8_t where, const Frame& f) const
{
    // Where a script says its text list is: 0 the object's own (a raised hot
    // tub's get-in, a phone booth's dialing), 1 the one it shares, 2 the
    // global one. A list without the entry leaves it to the others.
    // (Also for a global script: talking in bed is "Anim - Sim & Object by
    // Index" with an entry of the bed's list.)
    switch (where) {
    case 1: return {f.semi_group, f.private_group, f.group, group_ids::GlobalBehavior};
    case 2: return {group_ids::GlobalBehavior};
    default: return {f.private_group, f.semi_group, f.group, group_ids::GlobalBehavior};
    }
}

const VmObject* SimAntics::other_sim(const VmObject& sim, Frame& f, VmObject& me)
{
    // The one a social is with, for the one playing: the running Sim if it's
    // another's animation, else the stack object, or one of the two Sims the
    // social's object keeps (A in its attribute 0, B in 1).
    if (sim.id != me.id && me.person) return &me;
    const VmObject* with = m_objects(f.stack_object);
    if (!with) return nullptr;
    if (with->person) return with->id == sim.id ? nullptr : with;
    for (size_t i = 0; i < 2 && i < with->attributes.size(); ++i) {
        const VmObject* party = with->attributes[i] > 0 ? m_objects(with->attributes[i]) : nullptr;
        if (party && party->person && party->id != sim.id) return party;
    }
    return nullptr;
}

std::string SimAntics::social_animation(const std::string& name, char mine, char theirs, const std::function<bool(const std::string&)>& exists)
{
    // The game's social lists leave out who it's between: "soc-hug-hugger"
    // is "a2c-soc-hug-hugger" for an adult with a child. Not every pair has
    // its own: a teen or an elder does as an adult does.
    const auto named = [&](char a, char b) { return std::string{a, '2', b, '-'} + name; };
    const auto grown = [](char c) { return c == 't' || c == 'e' ? 'a' : c; };
    const std::string first = named(mine, theirs);
    if (!exists) return first;
    for (const std::string& n : {first, named(mine, grown(theirs)), named(grown(mine), theirs), named(grown(mine), grown(theirs)),
             std::string{grown(mine), '-'} + name}) {
        if (exists(n)) return n;
    }
    // (A child with an adult where only two children have it, or the other
    // way round: each as with its own age.)
    if (const std::string n = named(grown(mine), grown(mine)); exists(n)) return n;
    return named('a', 'a');
}

std::pair<std::string, uint32_t> SimAntics::sim_animation_entry(uint16_t table, uint16_t index, uint8_t where, const Frame& f,
    const VmObject& sim, const VmObject* with)
{
    // 0x80 is the global list, wherever the script is ("a-standing-route-
    // fail", "a-facePose-smile-start"). It and the adults' list (0x81) give a
    // Sim of another age its own entry, where its list has one: hanging up at a
    // counter a child does something else than an adult ("c2o-Counter-put"),
    // whose animation lifted it off the floor.
    const uint16_t base = table == kGlobalAnimations ? kAdultAnimations : table;
    const uint16_t own = base == kAdultAnimations ? sim_text_table(sim) : base;
    for (uint32_t g : list_groups(table == kGlobalAnimations ? 2 : where, f)) {
        if (!g) continue;
        // (Entries can carry a note: "a2o-plateDessert-carry(carry)".)
        const auto entry = [&](uint16_t t) { return animation_entry(m_names ? m_names(g, t, index) : m_library.text(g, t, index)); };
        if (own != base) {
            if (std::string n = entry(own); names_animation(n) && there(n)) return {std::move(n), g};
        }
        std::string n = entry(base);
        if (n.empty() || n == ".") continue;
        if (table == kSocialAnimations && !names_animation(n)) n = social_animation(n, age_letter(sim), with ? age_letter(*with) : 'a', animation_exists);
        return {std::move(n), g};
    }
    return {};
}

std::optional<SimAntics::PlanStep> SimAntics::animation_names(const BehaviorInstruction& ins, Frame& f, VmObject& me, bool sim, bool& failed)
{
    failed = false;
    // (One entry can list a pose for the hand and one for the arm; the first is
    // what's played here, the rest is for overlays.)
    auto names = [&](uint32_t g, uint16_t t, uint16_t i) {
        const std::string entry = animation_entry(m_names ? m_names(g, t, i) : m_library.text(g, t, i));
        return entry.substr(0, entry.find(','));
    };
    // Operands: the animation's index (a literal, or with flag 0x04 in
    // operand 2 the parameter it is in).
    int16_t index = static_cast<int16_t>(ins.operand16(0));
    if (ins.operands[2] & 0x04) {
        auto v = at(f.args, index);
        if (!v) {
            failed = true;
            unknown("animation index parameter missing");
            return std::nullopt;
        }
        index = *v;
    }
    if (index < 0) return std::nullopt;
    PlanStep step;
    if (sim) {
        // At 6 the text list holding the names (0x81 adults, 0x82
        // children, ...; 0x80: the one for the Sim's age, as the clothes
        // change spin uses) and at 7 where it is (2: the global lists).
        const uint16_t table = ins.operands[6];
        // The IK object: at 9 where its id is, at 10-11 which (usually the
        // stack object: the espresso machine whose lever a hand reaches for).
        // In a social, the other Sim.
        if (const auto ik = get(ins.operands[9], static_cast<int16_t>(ins.operand16(10)), f, me); ik && *ik > 0) step.ik_object = *ik;
        const VmObject* with = step.ik_object ? m_objects(step.ik_object) : nullptr;
        if (!with || !with->person || with->id == me.id) with = other_sim(me, f, me);
        uint32_t found_in = 0;
        std::tie(step.sim_animation, found_in) = sim_animation_entry(table, static_cast<uint16_t>(index), ins.operands[7], f, me, with);
        // (One entry can list a pose for the hand and one for the arm; the
        // first is what's played here, the rest is for overlays.)
        step.sim_animation = step.sim_animation.substr(0, step.sim_animation.find(','));
        if (step.sim_animation.empty() || step.sim_animation == "-" || step.sim_animation == ".") return std::nullopt;
        step.object = f.stack_object; // what it's with (the chair a get-in is into)
        // Played mirrored, left for right: with flag 0x01 in operand 8 if
        // temp 3 says so, else with flag 0x01 in operand 2.
        step.mirrored = (ins.operands[8] & 0x01) ? me.temps[3] != 0 : (ins.operands[2] & 0x01) != 0;
        // "CT - Anim - Serve" asks for its hand-over with the flip of the
        // serving that follows, but "a2o-serve-trans-mirror" is drawn from the
        // right hand to the left, the way a mirrored serving needs it (and
        // "Event - Serve - Trans" moves the plate): flipped with it, her arms
        // would go the other way from the plate.
        if (step.sim_animation == "a2o-serve-trans-mirror") step.mirrored = !step.mirrored;
        // With flag 0x01 in operand 8 the stack object plays its half: the
        // object list's (adults' 0x81 with 0x86, children's 0x82 with 0x192, ...)
        // animation of the same name, "o2a-" for "a2o-". (SimPE's PJSE reads
        // that flag as "flip flag in temp 3", above; the pairing keys off
        // it because the scripts that set it are the ones with an object
        // half.) Not the entry at the same place: the lists don't line up
        // (a dining chair's get-in is 31 in its Sim list and 11 in its
        // object list, where 31 is "scoot out", which left every chair out).
        const std::string& s = step.sim_animation;
        if ((ins.operands[8] & 0x01) && table != kSocialAnimations && found_in && s.size() > 4 && s[1] == '2' && s[3] == '-') {
            auto same = [](std::string_view a, std::string_view b) {
                return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                    return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
                });
            };
            // (A child's from the children's object list, or failing that the
            // adults', played as its own; so for the other ages.)
            const auto look = [&](uint16_t object_table, const std::string& want) {
                for (uint16_t i = 0, misses = 0; i < 512 && misses < 16; ++i) {
                    std::string o = names(found_in, object_table, i);
                    misses = o.empty() ? misses + 1 : 0;
                    if (!same(o, want) || (object_table != kObjectAnimations && !there(o))) continue;
                    step.object_animation = std::move(o);
                    step.object = f.stack_object;
                    return true;
                }
                return false;
            };
            const char age = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
            if (age == 'a' || !look(object_text_table(age), std::string("o2") + age + s.substr(3))) look(kObjectAnimations, "o2a" + s.substr(3));
        }
        return step;
    }
    // An object's animation: from the object list (0x86); at 6 and 7 where the object's id is.
    const auto object = get(ins.operands[6], static_cast<int16_t>(ins.operands[7]), f, me);
    if (!object) {
        failed = true;
        return std::nullopt;
    }
    // Played mirrored: with flag 0x01 in operand 10 if temp 3 says so, else
    // with flag 0x01 in operand 2 (as Animate Sim's flip flag).
    step.mirrored = (ins.operands[10] & 0x01) ? me.temps[3] != 0 : (ins.operands[2] & 0x01) != 0;
    // Flag 0x80 in operand 3: played backwards (flowers "unwilt" with their
    // wilting; a coffee pot empties as it filled). 0x40: nothing waits for it
    // (a watered flower droops or stands up as the Sim goes on to the next;
    // its events script hears it end).
    step.backwards = (ins.operands[3] & 0x80) != 0;
    step.on_its_own = (ins.operands[3] & 0x40) != 0;
    // A shared (semi-global) list holds "." where each object's own list
    // names the animation: the animated object's own lists come first, and
    // "." means look further. Unless the shared one is meant (1 at operand
    // 9, 2 for the global one): a bag thrown into a can plays the can's.
    // With a child, a toddler, a teen or an elder the entry of their own
    // object list, where it has one.
    const VmObject* animated = m_objects(*object);
    std::vector<uint32_t> groups = list_groups(ins.operands[9], f);
    if (animated) {
        if (ins.operands[9] == 0) groups.insert(groups.begin(), animated->private_group);
        groups.push_back(animated->semi_group);
        groups.push_back(animated->private_group);
    }
    const uint16_t own = me.person ? object_text_table(age_letter(me)) : kObjectAnimations;
    for (uint32_t g : groups) {
        if (!g) continue;
        step.object_animation = names(g, kObjectAnimations, static_cast<uint16_t>(index));
        // (Only for what an object does with a Sim; what it does by itself is
        // the same with every age.)
        if (own != kObjectAnimations && (!names_animation(step.object_animation) || step.object_animation[1] == '2')) {
            if (std::string theirs = names(g, own, static_cast<uint16_t>(index)); names_animation(theirs) && there(theirs)) step.object_animation = std::move(theirs);
        }
        if (!step.object_animation.empty() && step.object_animation != ".") break;
    }
    if (step.object_animation.empty() || step.object_animation == "-" || step.object_animation == ".") return std::nullopt;
    step.object = *object;
    return step;
}

SimAntics::Step SimAntics::animate(const BehaviorInstruction& ins, Frame& f, VmObject& me, bool sim)
{
    if (m_mode == Mode::Check) return unknown("animating would wait");
    if (m_mode == Mode::Plan && !m_names) return Step::True;
    bool failed = false;
    auto step = animation_names(ins, f, me, sim, failed);
    if (failed) return Step::Unknown;
    if (!step) return Step::True;
    if (m_mode == Mode::Plan) {
        // Only the interaction's own object is followed.
        if (!sim && step->object != f.stack_object) return Step::True;
        m_plan->steps.push_back(std::move(*step));
        if (m_plan->steps.size() >= (sim ? m_plan_limit : m_plan_limit * 2)) {
            m_stop = true;
            return unknown("long enough");
        }
        return Step::True;
    }
    // The game starts a new object's main as it's made, before the script
    // that made it goes on; here it starts a tick later. A pose it takes as
    // it starts doesn't undo the one its maker has given it since: a shop's
    // basket stood up again on the shopper's hand, not hung from it.
    if (!sim && m_mode == Mode::Live && step->object) {
        if (std::find(pending_mains.begin(), pending_mains.end(), step->object) != pending_mains.end()) m_posed_by_maker.insert(step->object);
        if (m_main_starting && step->object == m_main_starting && me.id == m_main_starting && m_posed_by_maker.contains(step->object)) return Step::True;
    }
    ++m_thread->animations;
    Wait w;
    w.kind = WaitKind::Animate;
    w.animation = std::move(*step);
    // The script the animation's events call (operand bytes 4-5; 0 for none).
    if (sim) w.event_tree = ins.operand16(4);
    if (!sim && m_mode == Mode::Live && w.animation.object) {
        // An object's: its events script hears when it ends (or nothing
        // does, when it names none: what played before is forgotten).
        if (ins.operand16(4)) object_events[w.animation.object] = {me.id, ins.operand16(4), f.private_group, f.semi_group, f.stack_object};
        else object_events.erase(w.animation.object);
    }
    w.object = w.animation.object;
    return wait(std::move(w));
}

SimAntics::Step SimAntics::run_tree_by_name(const BehaviorInstruction& ins, std::vector<Frame>& stack, VmObject& me)
{
    // The script's name is entry (operand 4) - 1 of a text list 0x12F:
    // the global one with flag 0x01 in operand 2, else the running
    // script's own; it is looked for among the stack object's scripts.
    Frame& f = stack.back();
    if (ins.operands[4] == 0) return Step::False;
    std::string name;
    if (ins.operands[2] & 0x01) {
        name = m_library.text(group_ids::GlobalBehavior, 0x12F, static_cast<uint16_t>(ins.operands[4] - 1));
    } else {
        for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
            if (g && !(name = m_library.text(g, 0x12F, static_cast<uint16_t>(ins.operands[4] - 1))).empty()) break;
        }
    }
    if (name.empty()) return unknown("run tree by name: no name");
    const VmObject* target = m_objects(f.stack_object);
    if (!target) return Step::False;
    uint16_t id = 0;
    for (uint32_t g : {target->private_group, target->semi_group}) {
        if (g && (id = m_library.find_by_name(g, name))) break;
    }
    if (!id) return Step::False;
    // Its arguments (operand 2, bits 0x30): 0x20 the running script's own
    // parameters, passed on (a food price worked out from the units the
    // caller was given); else written out (0x10); else the temps.
    std::vector<int16_t> args;
    if ((ins.operands[2] & 0x30) == 0x20) {
        args = f.args;
        args.resize(std::max<size_t>(args.size(), 4), 0);
    } else if (ins.operands[2] & 0x30) {
        for (size_t i = 0; i < 3; ++i) {
            const auto v = get(ins.operands[6 + i * 3], static_cast<int16_t>(ins.operand16(7 + i * 3)), f, me);
            args.push_back(v.value_or(0));
        }
    } else {
        args.assign(me.temps.begin(), me.temps.begin() + 4);
    }
    if (stack.size() > static_cast<size_t>(kMaxDepth)) return unknown("scripts nested too deep");
    const int16_t so = f.stack_object;
    if (!push(stack, id, target->private_group, target->semi_group, so, std::move(args))) return Step::False;
    return Step::Pushed;
}

size_t SimAntics::function_entry(uint16_t function)
{
    // Scripts name functions as The Sims did (prepare food, cook, flat
    // surface, dispose, eat, pick up from a slot, wash dishes, eating
    // surface, sit, stand, serving surface, clean, gardening, wash hands,
    // repair); The Sims 2's function tables put the engine's own (init,
    // main, load, ...) first, so those sit further down.
    static constexpr size_t kEntries[] = {18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 14, 28, 16, 17, 29};
    return function < std::size(kEntries) ? kEntries[function] : SIZE_MAX;
}

SimAntics::Step SimAntics::manage_inventory(const BehaviorInstruction& ins, Frame& f, VmObject& me)
{
    // Operands, as the game's scripts use them: whose inventory (0) and,
    // for a Sim's or an object's, the variable naming it (1, 2-3); what to
    // do (4); a token's GUID (5-8, 0 for any); a mode (9); then two
    // variables (10, 11-12 and 13, 14-15). Tokens and properties count
    // from 1, as the scripts loop over them ("Kill All" starts at 1).
    //   0 add a token, 1 remove the one at the first variable,
    //   3 the next token with the GUID after the one the first variable is
    //     at (it moves on to it; none left: false), 4 add a property (the
    //     second variable) to the token at the first,
    //   6 take out the token at the first variable to read or change,
    //   7 its property (first variable) into the second, 8 set its
    //     property (first) to the second, 9 put it back,
    //   10 count the tokens with the GUID into the second.
    // Other operations, and other modes, aren't followed yet: checks see
    // nothing; live scripts carry on as though they went through.
    const uint8_t operation = ins.operands[4];
    const uint32_t guid = static_cast<uint32_t>(ins.operands[5] | ins.operands[6] << 8 | ins.operands[7] << 16) | static_cast<uint32_t>(ins.operands[8]) << 24;
    // Mode 0x04 on an add: the stack object itself is put away (a shop's
    // basket into the shopper's inventory, to be brought out at home).
    const bool object_add = operation == 0 && (ins.operands[9] & 0x04);
    const bool known = object_add || (ins.operands[9] == 0 && (operation <= 1 || operation == 3 || operation == 4 || (operation >= 6 && operation <= 10)));
    if (!known) return stand_in(ins.opcode, m_mode == Mode::Live ? Step::True : Step::False);
    const bool changes = operation == 0 || operation == 1 || operation == 4 || operation == 9;
    if (changes && m_mode != Mode::Live) return Step::False; // a check changes nothing
    // The lot's and the neighborhood's (0, 1) are one each; a Sim's or an
    // object's is named by the variable.
    const uint8_t whose = ins.operands[0];
    int owner = 0;
    if (whose > 1) {
        const auto o = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        if (!o) return Step::False;
        owner = *o;
    }
    const std::pair<int, int> key{whose, owner};
    std::vector<InventoryToken>& tokens = m_inventories[key];
    auto var = [&](size_t at) { return get(ins.operands[at], static_cast<int16_t>(ins.operand16(at + 1)), f, me); };
    auto put_var = [&](size_t at, int16_t v) { return set(ins.operands[at], static_cast<int16_t>(ins.operand16(at + 1)), v, f, me); };
    auto token_at = [&](size_t at) -> InventoryToken* {
        const auto i = var(at);
        return i && *i >= 1 && static_cast<size_t>(*i) <= tokens.size() ? &tokens[static_cast<size_t>(*i - 1)] : nullptr;
    };
    switch (operation) {
    case 0: {
        InventoryToken t{guid, {}, 0, {}};
        // An object put away as it (the stack object, not a Sim): kept,
        // to be made again where the inventory is next used.
        const VmObject* o = m_objects(f.stack_object);
        if (object_add && (!o || o->person)) return Step::False;
        if (o && !o->person && f.stack_object != me.id) {
            t.object_guid = o->guid;
            t.object_attributes = o->attributes;
        }
        tokens.push_back(std::move(t));
        return Step::True;
    }
    case 1: {
        const auto i = var(10);
        if (!i || *i < 1 || static_cast<size_t>(*i) > tokens.size()) return Step::False;
        tokens.erase(tokens.begin() + (*i - 1));
        return Step::True;
    }
    case 3: {
        const auto after = var(10);
        if (!after) return Step::False;
        for (size_t i = static_cast<size_t>(std::max<int>(0, *after)); i < tokens.size(); ++i) {
            if (guid && tokens[i].guid != guid) continue;
            return put_var(10, static_cast<int16_t>(i + 1)) ? Step::True : Step::False;
        }
        return Step::False;
    }
    case 4: {
        InventoryToken* t = token_at(10);
        const auto v = var(13);
        if (!t || !v) return Step::False;
        t->properties.push_back(*v);
        return Step::True;
    }
    case 6: {
        InventoryToken* t = token_at(10);
        if (!t) return Step::False;
        m_temp_tokens[me.id] = {*t, key, *var(10)};
        return Step::True;
    }
    case 7:
    case 8: {
        const auto it = m_temp_tokens.find(me.id);
        const auto p = var(10);
        if (it == m_temp_tokens.end() || !p || *p < 1) return Step::False;
        std::vector<int16_t>& props = it->second.token.properties;
        const size_t at = static_cast<size_t>(*p - 1);
        if (operation == 7) return at < props.size() && put_var(13, props[at]) ? Step::True : Step::False;
        const auto v = var(13);
        if (!v) return Step::False;
        if (at >= props.size()) props.resize(at + 1, 0);
        props[at] = *v;
        return Step::True;
    }
    case 9: {
        const auto it = m_temp_tokens.find(me.id);
        if (it == m_temp_tokens.end()) return Step::False;
        std::vector<InventoryToken>& in = m_inventories[it->second.inventory];
        const int i = it->second.index;
        if (i < 1 || static_cast<size_t>(i) > in.size()) return Step::False;
        in[static_cast<size_t>(i - 1)] = it->second.token;
        return Step::True;
    }
    case 10: {
        const auto n = std::count_if(tokens.begin(), tokens.end(), [&](const InventoryToken& t) { return !guid || t.guid == guid; });
        return put_var(13, static_cast<int16_t>(n)) ? Step::True : Step::False;
    }
    default: return Step::False;
    }
}

SimAntics::Step SimAntics::run_functional_tree(const BehaviorInstruction& ins, std::vector<Frame>& stack, const VmObject& me)
{
    // The stack object's action for a function (its function table, OBJf).
    Frame& f = stack.back();
    const VmObject* target = m_objects(f.stack_object);
    if (!target || !target->private_group) return Step::False;
    const auto& functions = m_library.functions(target->private_group, target->definition_instance);
    const size_t function = function_entry(ins.operand16(0));
    if (function >= functions.size()) return Step::False;
    // Flags (operand 2): 2 passes the caller's parameters on; 4 runs only
    // the function's check (can the Sim sit there?), not the function: a
    // book's "find a place to read" asks a chair that first, then sits.
    const bool check_only = (ins.operands[2] & 0x04) != 0;
    const uint16_t tree = check_only ? functions[function].first : functions[function].second;
    if (check_only && !tree && functions[function].second) return Step::True; // no check: it can
    if (!tree) return Step::False;
    if (stack.size() > static_cast<size_t>(kMaxDepth)) return unknown("scripts nested too deep");
    const int16_t so = f.stack_object;
    // Otherwise the function gets the Sim's temps as its parameters, as
    // its check does: the food a counter is to prepare (temps 0 and 1).
    // Given none, a counter asked to prep cereal took it as "what can you
    // prepare?", said no, and the Sim stood at it and gave up.
    std::vector<int16_t> args(me.temps.begin(), me.temps.end());
    if (ins.operands[2] & 0x02) args = f.args;
    if (!push(stack, tree, target->private_group, target->semi_group, so, std::move(args))) return Step::False;
    return Step::Pushed;
}

void SimAntics::count_down_lockouts(std::unordered_map<int16_t, VmObject>& objects, int ticks)
{
    // Each tick takes one off every object's lockout count.
    for (auto& [id, o] : objects) {
        if (o.data.size() > kLockoutCount && o.data[kLockoutCount] > 0)
            o.data[kLockoutCount] = static_cast<int16_t>(std::max(0, o.data[kLockoutCount] - ticks));
    }
}

bool SimAntics::is_place_taken(int16_t id) const
{
    const VmObject* made = m_objects(id);
    const auto here = where ? where(id) : std::nullopt;
    if (!made || !here) return false;
    // Object data 8, flags: "allow object intersection", "allow object and
    // person intersection".
    constexpr size_t kFlags = 8;
    constexpr int kShares = 1 << 1 | 1 << 2;
    if (made->data.size() > kFlags && (made->data[kFlags] & kShares) != 0) return false;
    return std::any_of(object_ids.begin(), object_ids.end(), [&](int16_t other) {
        const VmObject* o = other == id ? nullptr : m_objects(other);
        if (!o || o->guid != made->guid || o->container != 0) return false;
        const auto there = where(other);
        return there && there->level == here->level && std::floor(there->x) == std::floor(here->x) && std::floor(there->y) == std::floor(here->y);
    });
}

void SimAntics::count_person_ticks(std::unordered_map<int16_t, VmObject>& objects, int ticks)
{
    for (auto& [id, o] : objects) {
        if (!o.person || o.person_data.size() <= kTickCounter) continue;
        int16_t& count = o.person_data[kTickCounter];
        count = static_cast<int16_t>(std::min(32767, count + ticks)); // (left alone for long, it stays at the most it can hold)
    }
}

SimAntics::Step SimAntics::array_operation(const BehaviorInstruction& ins, Frame& f, VmObject& me)
{
    // Array Operation, as the game's tools decode it: on my array or the
    // stack object's (operand 2), number (3, 4); what to do (1); a value's
    // place (data owner 5, index 6-7) and an iterator's (8, 9-10).
    VmObject* o = ins.operands[2] == 0 ? &me : m_objects(f.stack_object);
    if (!o) return m_mode == Mode::Check ? unknown("no stack object") : Step::False;
    // Checks don't keep what they change: an array a check changes is put
    // back after.
    std::vector<int16_t>* a = object_array(*o, static_cast<int16_t>(ins.operands[3] | ins.operands[4] << 8));
    if (!a) return unknown("no such array");
    const uint8_t value_owner = ins.operands[5], iterator_owner = ins.operands[8];
    const int16_t value_index = static_cast<int16_t>(ins.operands[6] | ins.operands[7] << 8);
    const int16_t iterator_index = static_cast<int16_t>(ins.operands[9] | ins.operands[10] << 8);
    auto value = [&] { return get(value_owner, value_index, f, me); };
    auto iterator = [&] { return get(iterator_owner, iterator_index, f, me); };
    const bool check = m_mode == Mode::Check;
    switch (ins.operands[1]) {
    case 0: // clear
        if (check) return unknown("it would change an array");
        a->clear();
        return Step::True;
    case 1: // its size, into the value's place
        return set(value_owner, value_index, static_cast<int16_t>(a->size()), f, me) ? Step::True : unknown("can't store the size");
    case 2: // resized to the value
    case 3: // every element set to the value
    case 4: // the value onto the front
    case 5: // the value onto the back
    case 6: { // the value in at the iterator's position
        const auto v = value();
        if (!v) return Step::Unknown;
        if (check) return unknown("it would change an array");
        if (ins.operands[1] == 2) a->resize(static_cast<size_t>(std::clamp<int>(*v, 0, 1024)), 0);
        if (ins.operands[1] == 3) std::fill(a->begin(), a->end(), *v);
        if (ins.operands[1] == 4) a->insert(a->begin(), *v);
        if (ins.operands[1] == 5) a->push_back(*v);
        if (ins.operands[1] == 6) {
            const auto at_i = iterator();
            if (!at_i) return Step::Unknown;
            if (*at_i < 0 || static_cast<size_t>(*at_i) > a->size()) return Step::False;
            a->insert(a->begin() + *at_i, *v);
        }
        return Step::True;
    }
    case 7: // the front one off
    case 8: // the back one off
        if (a->empty()) return Step::False;
        if (check) return unknown("it would change an array");
        if (ins.operands[1] == 7) a->erase(a->begin());
        else a->pop_back();
        return Step::True;
    case 9: { // the one at the iterator's position off
        const auto at_i = iterator();
        if (!at_i) return Step::Unknown;
        if (*at_i < 0 || static_cast<size_t>(*at_i) >= a->size()) return Step::False;
        if (check) return unknown("it would change an array");
        a->erase(a->begin() + *at_i);
        return Step::True;
    }
    case 10: { // the iterator on to the next element equal to the value (from where it is), false if none
        const auto v = value();
        const auto from = iterator();
        if (!v || !from) return Step::Unknown;
        for (size_t i = static_cast<size_t>(std::max<int>(*from, 0)); i < a->size(); ++i) {
            if ((*a)[i] != *v) continue;
            return set(iterator_owner, iterator_index, static_cast<int16_t>(i), f, me) ? Step::True : unknown("can't store the iterator");
        }
        return Step::False;
    }
    case 11: { // two elements swapped: at the value's and the iterator's positions
        const auto i = value();
        const auto j = iterator();
        if (!i || !j) return Step::Unknown;
        if (*i < 0 || *j < 0 || static_cast<size_t>(*i) >= a->size() || static_cast<size_t>(*j) >= a->size()) return Step::False;
        if (check) return unknown("it would change an array");
        std::swap((*a)[static_cast<size_t>(*i)], (*a)[static_cast<size_t>(*j)]);
        return Step::True;
    }
    case 12: // sorted highest first
    case 13: // sorted lowest first
        if (check) return unknown("it would change an array");
        if (ins.operands[1] == 12) std::sort(a->begin(), a->end(), std::greater<int16_t>());
        else std::sort(a->begin(), a->end());
        return Step::True;
    default: return unknown(std::format("operation {} not known", ins.operands[1]));
    }
}

SimAntics::Step SimAntics::find_best_object_for_function(const BehaviorInstruction& ins, Frame& f, VmObject& me)
{
    // The best object for a function becomes the stack object: scored as
    // the engine scores it (as FreeSO reimplements it for The Sims): the
    // object's own value for the function (its surface value, say) less a
    // third of the distance in sixteenths of a tile, a floor up or down
    // counting as 30 tiles. Objects whose value for it is 0 aren't
    // considered.
    const uint16_t which = ins.operand16(0);
    const size_t function = function_entry(which);
    // The object data with each function's value (the game's data labels):
    // prep, cook, surface, dispose, -, -, wash dish, eating surface, -, -,
    // serving surface, dirty level, gardening, wash hands, repair.
    static constexpr int kValue[] = {31, 32, 33, 36, -1, -1, 37, 38, -1, -1, 61, 39, 64, 65, 15};
    const int value_at = which < std::size(kValue) ? kValue[which] : -1;
    // Flag 8: near the object operands 3-5 name rather than near me. What
    // plans where a served meal's plates go is out of the world and asks
    // for tables near the food; measured from itself every table was as
    // far, and the plates went out to the garden.
    int16_t from = me.id;
    if (ins.operands[2] & 0x08) {
        const auto named = get(ins.operands[3], static_cast<int16_t>(ins.operands[4] | ins.operands[5] << 8), f, me);
        if (named && *named) from = *named;
    }
    int16_t best = 0;
    float best_score = -1e9f;
    for (int16_t id : object_ids) {
        const VmObject* o = m_objects(id);
        if (!o || o->person || !o->private_group || id == me.id) continue;
        // A locked-out object is passed over (a script sets "lockout count",
        // object data 25, on one it found but can't use, then searches again).
        if (o->data.size() > kLockoutCount && o->data[kLockoutCount] > 0) continue;
        const auto& functions = m_library.functions(o->private_group, o->definition_instance);
        if (function >= functions.size() || !functions[function].second) continue;
        if (functions[function].first && !function_allowed(functions[function].first, *o, me)) continue;
        float score = 0;
        if (value_at >= 0) {
            const int value = static_cast<size_t>(value_at) < o->data.size() ? o->data[static_cast<size_t>(value_at)] : 0;
            if (value <= 0) continue;
            score = static_cast<float>(value);
        }
        int levels = 0;
        const float d = distance(from, id, levels).value_or(50.0f);
        score -= 16.0f * std::sqrt(d * d + 900.0f * static_cast<float>(levels * levels)) / 3.0f;
        if (score > best_score) {
            best_score = score;
            best = id;
        }
    }
    if (!best) return Step::False;
    f.stack_object = best;
    return Step::True;
}

} // namespace genie
