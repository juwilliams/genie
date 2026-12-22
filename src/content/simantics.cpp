#include "content/simantics.h"

#include "content/hash.h"
#include "content/string_table.h"

#include <algorithm>
#include <cmath>
#include <cctype>

#include <cstdlib>
#include <cstring>
#include <format>

namespace genie {
namespace {

uint64_t key_of(uint32_t group, uint16_t id) { return static_cast<uint64_t>(group) << 16 | id; }

// Where a script or constants id lives: below 0x1000 the global scripts,
// then the object's own, then its shared ones.
uint32_t group_for(uint16_t id, uint32_t private_group, uint32_t semi_group)
{
    return id < 0x1000 ? group_ids::GlobalBehavior : id < 0x2000 ? private_group : semi_group;
}

// Where an expression reads or writes. The numbering is the game's.
namespace source {
constexpr uint8_t MyAttribute = 0, StackAttribute = 1, MySemiAttribute = 2, MyData = 3, StackData = 4,
                  StackSemiAttribute = 5, Global = 6, Literal = 7, Temp = 8, Param = 9, StackObjectId = 10,
                  TempByTemp = 11, StackTemp = 13, CheckTreeAdRange = 12, MyMotive = 14, StackMotive = 15, StackMotiveByTemp = 17, MyPersonData = 18, StackPersonData = 19, StackDefinition = 21,
                  StackAttributeByParam = 22, Local = 25, Constant = 26, CheckTreeAdPersonality = 28, CheckTreeAdMin = 29, MyPersonDataByTemp = 30,
                  StackPersonDataByTemp = 31, StackSemiAttributeByParam = 50, StackSlot = 16, MySlot = 20,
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
    t.wait = {};
    m_steps = 0;
    m_reason.clear();
    m_mode = Mode::Live;
    m_thread = &t;
    const Step s = execute(t.stack, *me, rerun ? std::nullopt : std::optional<Step>(result ? Step::True : Step::False));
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
    reach(*me, t.wait.reach_target, t.wait.reach_put, t.wait.reach_slot);
    m_mode = outer;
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
    if (!push(stack, t.wait.event_tree, at.private_group, at.semi_group, at.stack_object, {event})) return out;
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

void SimAntics::end_overlay(VmObject& sim, const OverlayEvents& o)
{
    // The overlay's script hears event 9999 (the global constants' "ended",
    // 0x124 #2), with its fifth parameter 1: stopped rather than run out
    // (the scripts start their next overlay only when it's 0). Run at once,
    // on a scratch thread, as the animations' own events are.
    if (!m_objects(o.stack_object)) return; // (gone since: another lot)
    std::vector<Frame> stack;
    if (!push(stack, o.tree, o.private_group, o.semi_group, o.stack_object, {9999, 0, 0, 0, 1})) return;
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

void SimAntics::run_entry(int16_t id, size_t entry, const std::function<void(const PlanStep&)>& animate)
{
    VmObject* o = m_objects(id);
    if (!o || !o->private_group) return;
    const auto& functions = m_library.functions(o->private_group, o->definition_instance);
    if (entry >= functions.size() || !functions[entry].second) return;
    run_scratch(id, functions[entry].second, o->private_group, o->semi_group, {}, animate);
}

void SimAntics::run_object_threads(int ticks, const std::function<void(int16_t owner, const PlanStep&)>& animate)
{
    if (m_thread) return; // (never from inside a running script)
    constexpr size_t kMain = 1;
    const std::vector<int16_t> starting = std::move(pending_mains);
    pending_mains.clear();
    for (const int16_t id : starting) {
        VmObject* o = m_objects(id);
        if (!o || o->person || !o->private_group || object_threads.count(id)) continue;
        const auto& functions = m_library.functions(o->private_group, o->definition_instance);
        if (functions.size() <= kMain || !functions[kMain].second) continue;
        Thread t = start(functions[kMain].second, *o, *o, id);
        if (!t.done) object_threads.emplace(id, std::move(t));
        else if (!t.error.empty() && trace) trace(std::format("main of {} stopped: {}", id, t.error));
    }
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
        if (t.done || !m_objects(t.me)) {
            if (!t.error.empty() && trace) trace(std::format("main of {} stopped: {}", it->first, t.error));
            it = object_threads.erase(it);
        } else {
            ++it;
        }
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
    const std::function<void(const PlanStep&)>& animate)
{
    VmObject* o = m_objects(id);
    if (!o) return;
    const size_t entry = tree; // (for what a stop is reported as)
    Thread scratch;
    scratch.me = id;
    if (!push(scratch.stack, tree, private_group, semi_group, o->id, std::move(args))) return;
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

bool SimAntics::function_allowed(uint16_t check, const VmObject& object, const VmObject& me)
{
    std::vector<Frame> stack;
    if (!push(stack, check, object.private_group, object.semi_group, object.id, {})) return true;
    // Worked out on a copy of the Sim (checks leave notes in its temps), on
    // a scratch thread, as a check: nothing waits or changes.
    VmObject who = me;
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
        if (stack.empty()) return Step::False;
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
            if (++m_steps > limit) return unknown(m_mode == Mode::Live ? "ran too long without waiting" : "script ran too long");
            if (m_thread) ++m_thread->steps_since_wait;
            m_running = me.id;
            s = ins.opcode >= 0x100 ? call(ins, stack, me) : primitive(ins, stack, me);
            if (s == Step::Unknown && on_gap) {
                on_gap(me.id, std::format("{}: {}", ins.opcode >= 0x100 ? std::string("calling a script") : primitive_name(ins.opcode),
                    m_last_reason));
            }
            if (trace) {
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
            // Each script has its own stack object: one a called script
            // picks (to read a Sim's age, say) isn't handed back.
            stack.pop_back();
            if (stack.empty()) return r;
            returned = r;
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
    case source::MyData:
        if (index == 11) return me.id; // object id
        if (index == kRoomData && room_of) {
            if (const auto room = room_of(me.id)) return *room;
        }
        v = at(me.data, index);
        break;
    case source::StackData:
        if (index == 11) return stack->id;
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
        if (m_mode != Mode::Check && grows && index >= 0 && index < 512) return int16_t{0};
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
        default: return unknown(std::format("expression operator {} not supported yet", op));
        }
    }
    case 0x20: { // Test Object Type: does the object an id names have this GUID?
        uint32_t guid = 0;
        for (int i = 0; i < 4; ++i) guid |= static_cast<uint32_t>(ins.operands[static_cast<size_t>(i)]) << (8 * i);
        const auto id = get(ins.operands[6], static_cast<int16_t>(ins.operand16(4)), f, me);
        if (!id) return Step::Unknown;
        const VmObject* o = m_objects(*id);
        return truth(o && o->guid == guid);
    }
    case 0x08: { // Random Number: a value from 0 up to (not including) the range
        const auto range = get(static_cast<uint8_t>(ins.operand16(6)), static_cast<int16_t>(ins.operand16(4)), f, me);
        if (!range) return Step::Unknown;
        if (*range <= 0) return unknown("random number with no range");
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
            return truth(o && (kind == 26 || o->person));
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
            std::vector<int16_t> parts;
            for (int16_t id : object_ids) {
                const VmObject* p = m_objects(id);
                const int16_t lead = o->part_of ? o->part_of : o->id;
                const bool together = p && (p->part_of ? p->part_of : p->id) == lead;
                if (!p || p->person || p->private_group != o->private_group || p->definition[kMasterId] != o->definition[kMasterId] ||
                    (!together && std::abs(id - o->id) > 16)) {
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
            // North, east, south, west: -x, +y, +x, -y here.
            for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{0, 1}, std::pair{1, 0}, std::pair{0, -1}}) {
                for (int16_t id : object_ids) {
                    if (id == *anchor) continue;
                    const auto p = where(id);
                    if (p && p->level == here->level && static_cast<int>(std::floor(p->x)) == ax + dx &&
                        static_cast<int>(std::floor(p->y)) == ay + dy) {
                        beside.push_back(id);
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
        if (kind == 29) return truth(std::binary_search(neighbor_ids.begin(), neighbor_ids.end(), *current));
        if (kind == 28 || kind == 36) {
            // The next neighbor the one in temp 0 has a relationship with:
            // 28, family (its number 3, how they're related, isn't 0); 36,
            // with any of the state bits in temp 1 (married, engaged...).
            if (!neighbor_relationship) return unknown("the neighborhood's relationships aren't known");
            for (int16_t n : neighbor_ids) {
                if (n <= *current || n == me.temps[0]) continue;
                const bool match = kind == 28 ? neighbor_relationship(me.temps[0], n, 3) != 0
                                              : (neighbor_relationship(me.temps[0], n, 1) & me.temps[1]) != 0;
                if (!match) continue;
                return set(owner, index, n, f, me) ? Step::True : unknown("can't store the next neighbor");
            }
            return Step::False;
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
        // Operands: which number, the mode (low bits: 1 read, 2 write, 3
        // add, 0 only makes sure it's there), then where A, B and the value are.
        const auto a = get(ins.operands[2], static_cast<int16_t>(ins.operand16(3)), f, me);
        const auto b = get(ins.operands[5], static_cast<int16_t>(ins.operand16(6)), f, me);
        if (!a || !b) return Step::Unknown;
        const uint64_t key = static_cast<uint64_t>(static_cast<uint16_t>(*a)) << 32 | static_cast<uint64_t>(static_cast<uint16_t>(*b)) << 16 |
            ins.operands[0];
        int16_t& r = relationships[key];
        const uint8_t value_source = ins.operands[8];
        const int16_t value_index = static_cast<int16_t>(ins.operand16(9));
        switch (ins.operands[1] & 3) {
        case 2:
        case 3: {
            const auto v = get(value_source, value_index, f, me);
            if (!v) return Step::Unknown;
            r = static_cast<int16_t>(std::clamp((ins.operands[1] & 3) == 3 ? r + *v : *v, -100, 100));
            return Step::True;
        }
        case 1: return set(value_source, value_index, r, f, me) ? Step::True : unknown("can't store a relationship");
        default: return Step::True; // makes sure it's there
        }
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
        switch (ins.operands[0]) {
        // Loading ahead (new ages, visitors, clothes, objects), footprints
        // made to match a pose, wants worked out again, the loading screen:
        // genie loads as it needs and has nothing to redo.
        case 24: case 29: case 30: case 31: case 33: case 39: case 51: return Step::True;
        // The camera, the money that floats up, zits, the puck, faces: shown
        // later; the scripts go on as though done.
        case 1: case 3: case 28: case 41: case 44: case 53: return stand_in(ins.opcode, Step::True);
        // "Is It Ok to Idle Here", "Can Change Footprint?": yes, for now.
        case 43: case 49: return stand_in(ins.opcode, Step::True);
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
    case 0x11: { // Idle for Input: a tick at a time, until asked to stop
        if (m_mode == Mode::Live && m_thread->interrupted) {
            // Tell the scripts why: the "notified out of idle" flag.
            constexpr int kFlags = 8;
            if (auto v = at(me.data, kFlags)) put(me.data, kFlags, static_cast<int16_t>(*v | 0x40));
            return Step::True;
        }
        Wait w;
        w.kind = WaitKind::Idle;
        w.ticks = 1;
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
    case 0x14: return run_functional_tree(ins, stack);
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
        if (!d) return unknown("where objects are isn't known");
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
        if (m_objects(*id)) pending_mains.push_back(*id);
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
        return place_object(object, Put::Near, ref) ? Step::True : Step::False;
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
        const int slot = put ? std::max<int>(0, me.temps[0]) : 0;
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
        // the scripts set bit 3 for some takes too, which would play a put).
        // The Sim plays it, and the take or put happens at its "event=0"
        // (the hand at the piece), not as it starts.
        if ((ins.operands[9] & 0x08) && m_thread && !m_thread->stack.empty() && me.person) {
            const uint16_t entry = static_cast<uint16_t>((ins.operands[15] & 7) + (put ? 8 : 0));
            std::string name;
            for (uint32_t g : {f.private_group, f.group, f.semi_group}) {
                if (!g) continue;
                name = m_names ? m_names(g, 0x92, entry) : m_library.text(g, 0x92, entry);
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
                w.reach_pending = true;
                w.reach_put = put;
                w.reach_target = *target;
                w.reach_slot = slot;
                return wait(std::move(w));
            }
        }
        return reach(me, *target, put, slot) ? Step::True : Step::False;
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
        return push_interaction(f.stack_object, *object, interaction) ? Step::True : Step::False;
    }
    case 0x71: { // Snap Into: an object (three bytes from 0) into a slot (6, or a temp) of another (from 3)
        if (m_mode != Mode::Live) return Step::True;
        const auto what = get(ins.operands[0], static_cast<int16_t>(ins.operands[1] | ins.operands[2] << 8), f, me);
        const auto into = get(ins.operands[3], static_cast<int16_t>(ins.operands[4] | ins.operands[5] << 8), f, me);
        if (!what || !into) return Step::True;
        const VmObject* o = m_objects(*what);
        if (!o || *what == *into) return Step::True;
        // The slot: operand 6 itself, or (flag 0x01 of operand 9) the temp
        // operand 6 names. A chess piece goes to the square in temp 0 (the
        // board's slot n is square n); a remote goes into the hand in temp 0.
        int slot = ins.operands[6];
        if (ins.operands[9] & 0x01) slot = at(me.temps, ins.operands[6]).value_or(int16_t{0});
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
        const std::string material = m_library.text(o->private_group, 0x88, ins.operand16(0));
        if (material.empty()) return Step::True;
        std::string part;
        if (ins.operand16(3) != 0xFFFF) {
            part = m_library.text(o->private_group, 0x87, ins.operand16(3));
            if (part.empty()) return Step::True;
            for (char& ch : part) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        change_material(*id, material, part);
        return Step::True;
    }
    case 0x12: { // Remove Object Instance: me (0) or the stack object (1)
        if (m_mode != Mode::Live) return Step::True;
        const int16_t target = ins.operand16(0) == 0 ? me.id : f.stack_object;
        if (target != me.id) contain(target, 0, -1);
        if (remove_object && target != me.id) {
            remove_object(target);
            // Gone if the engine took it away (it only takes away what scripts made).
            if (!m_objects(target)) object_ids.erase(std::remove(object_ids.begin(), object_ids.end(), target), object_ids.end());
        }
        return Step::True;
    }
    case 0x32: { // Add/Change the Action String: an entry the check offers, about the stack object
        if (m_mode == Mode::Check && ins.operands[4] > 0) {
            const VmObject* about = m_objects(f.stack_object);
            const uint16_t table = ins.operand16(0) ? ins.operand16(0) : 0x12E;
            const uint32_t group = about && about->private_group ? about->private_group : f.private_group;
            std::string name = m_library.text(group, table, static_cast<uint16_t>(ins.operands[4] - 1));
            if (name.empty() && group != f.private_group) name = m_library.text(f.private_group, table, static_cast<uint16_t>(ins.operands[4] - 1));
            if (!name.empty()) {
                ActionString a;
                a.name = std::move(name);
                a.args = {f.stack_object, me.temps[0], me.temps[1], me.temps[2]};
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
    case 0x6C: // Animate Stop
        // A Sim's overlay: the entry (operand 0) of the Sim's text list
        // (operand 9 of an overlay, 6 of a stop: 0x81 adults, 0x82
        // children) in the running script's groups. An object's (0x86) is
        // played by Animate Object as well.
        if (ins.opcode == 0x6C && m_mode == Mode::Live) {
            // Animate Stop on a Sim (operands 3-5), and which (operand 7): 0
            // the one named (operands 0-1, list at 6), 1 all overlays, 3
            // every animation. An overlay with an events script hears it ended.
            const auto target = get(ins.operands[3], static_cast<int16_t>(ins.operand16(4)), f, me);
            VmObject* sim = target && *target > 0 ? m_objects(*target) : nullptr;
            auto it = sim && sim->person ? m_overlay_events.find(sim->id) : m_overlay_events.end();
            const uint8_t which = ins.operands[7];
            if (it != m_overlay_events.end() &&
                (which == 1 || which == 3 || (which == 0 && it->second.animation == ins.operand16(0) && it->second.table == ins.operands[6]))) {
                const OverlayEvents ended = it->second;
                m_overlay_events.erase(it);
                end_overlay(*sim, ended);
            }
        }
        if ((ins.opcode == 0x6B || ins.opcode == 0x6C) && m_mode == Mode::Live && overlay && me.person) {
            const uint16_t table = ins.opcode == 0x6B ? ins.operands[9] : ins.operands[6];
            if (table == 0x81 || table == 0x82) {
                std::string name;
                if (ins.opcode == 0x6B) {
                    for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
                        if (g && !(name = m_library.text(g, table, ins.operand16(0))).empty()) break;
                    }
                }
                // (Entries can carry a note: "a2o-plateDessert-carry(carry)".)
                name = name.substr(0, name.find('('));
                while (!name.empty() && name.back() == ' ') name.pop_back();
                if (ins.opcode == 0x6B && !name.empty()) {
                    OverlayEvents o;
                    o.animation = ins.operand16(0);
                    o.table = table;
                    o.tree = ins.operand16(4);
                    o.private_group = f.private_group;
                    o.semi_group = f.semi_group;
                    o.stack_object = f.stack_object;
                    if (o.tree) m_overlay_events[me.id] = o;
                    else m_overlay_events.erase(me.id);
                }
                if (ins.opcode == 0x6C || !name.empty()) overlay(me.id, name);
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
                for (uint32_t g : {o->private_group, f.group, f.private_group, f.semi_group, o->semi_group}) {
                    if (g && !(name = m_library.text(g, table, ins.operand16(0))).empty() && name != ".") break;
                }
                name = name.substr(0, name.find('('));
                while (!name.empty() && name.back() == ' ') name.pop_back();
                if (!name.empty() && name != "." && name != "-") object_overlay(o->id, name);
            }
        }
        return Step::True;
    case 0x79: { // Change Outfit
        // Operands: where the outfit's number is (1-3: a source and its
        // index, often the Sim's person data 8, the outfit it's to wear) and
        // the Sim (9-11). The rest picks among a GUID's outfits (shopping,
        // planning), which isn't done.
        if (m_mode != Mode::Live || !outfit) return Step::True;
        const auto value = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        const auto sim = get(ins.operands[9], static_cast<int16_t>(ins.operand16(10)), f, me);
        if (value && sim && *sim > 0) outfit(*sim, *value);
        return Step::True;
    }
    case 0x17: { // Play / Stop Sound Event
        // Operands: the sound (0-1: an entry of the script's own group's
        // "Sound ID Table", 0x4132, counted from 20000 or from 0) and how
        // (4: 0x40 stops it, else it plays). A piano's music, a stove's sizzle.
        if (m_mode != Mode::Live || !sound) return Step::True;
        const uint16_t id = ins.operand16(0);
        const uint16_t index = id >= 20000 ? static_cast<uint16_t>(id - 20000) : id;
        std::string name;
        for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
            if (g && !(name = m_library.text(g, 0x4132, index)).empty()) break;
        }
        if (!name.empty()) sound(me.id, !(ins.operands[4] & 0x40), name);
        return Step::True;
    }
    case 0x70: { // Effect Stop/Start
        // Operands: how (0 start, 2 stop; 0x0E with no effect: stop all on
        // it), the object (a source and its index), the effect (its index in
        // the "Effects" list, 0x8F, of the script's groups), and the bone
        // (an index in the object's "Object bones" list, 0x90).
        if (m_mode != Mode::Live || !effect) return Step::True;
        const uint8_t how = ins.operands[0];
        const auto object = get(ins.operands[1], static_cast<int16_t>(ins.operand16(2)), f, me);
        if (!object || !*object) return Step::True;
        const uint16_t index = ins.operand16(4);
        if (index == 0xFFFF) {
            if (how == 0x0E) effect(*object, false, "", "");
            return Step::True;
        }
        if (how != 0 && how != 2) return Step::True;
        std::string name;
        for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
            if (g && !(name = m_library.text(g, 0x8F, index)).empty()) break;
        }
        if (name.empty()) return Step::True;
        std::string bone;
        if (const VmObject* o = m_objects(*object); o && o->private_group) {
            bone = m_library.text(o->private_group, 0x90, ins.operands[6]);
        }
        effect(*object, how == 0, name, bone);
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
    case 0x33: // Manage Inventory: there's no family inventory yet. Checks see
        // nothing in it; live scripts (food tokens kept up to date as a
        // meal is made) carry on as though it went through.
        return stand_in(ins.opcode, m_mode == Mode::Live ? Step::True : Step::False);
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
        if (ins.operands[5] == 2) put(me.temps, (ins.operands[7] >> 4) & 7, int16_t{0}); // a three-way choice: the first
        return stand_in(ins.opcode, Step::True);
    }
    case 0x6F: // Change Light: lights don't change with scripts yet
        return stand_in(ins.opcode, Step::True);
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

std::optional<SimAntics::PlanStep> SimAntics::animation_names(const BehaviorInstruction& ins, Frame& f, VmObject& me, bool sim, bool& failed)
{
    failed = false;
    auto names = [&](uint32_t g, uint16_t t, uint16_t i) { return m_names ? m_names(g, t, i) : m_library.text(g, t, i); };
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
        uint16_t table = ins.operands[6];
        if (table == 0x80) {
            // Its age (person data 58): 1 toddler, 2 child, 32 baby; else adult's.
            const int16_t age = me.person_data.size() > 58 ? me.person_data[58] : 8;
            table = age == 1 ? 0x89 : age == 2 ? 0x82 : age == 32 ? 0x91 : 0x81;
        }
        uint32_t found_in = 0;
        if (ins.operands[7] == 2) {
            found_in = group_ids::GlobalBehavior;
            step.sim_animation = names(found_in, table, static_cast<uint16_t>(index));
        } else {
            for (uint32_t g : {f.group, f.private_group, f.semi_group}) {
                if (!g) continue;
                step.sim_animation = names(g, table, static_cast<uint16_t>(index));
                if (!step.sim_animation.empty() && step.sim_animation != ".") {
                    found_in = g;
                    break;
                }
            }
        }
        if (step.sim_animation.empty() || step.sim_animation == "-" || step.sim_animation == ".") return std::nullopt;
        step.object = f.stack_object; // what it's with (the chair a get-in is into)
        // Played mirrored, left for right: with flag 0x01 in operand 8 if
        // temp 3 says so, else with flag 0x01 in operand 2.
        step.mirrored = (ins.operands[8] & 0x01) ? me.temps[3] != 0 : (ins.operands[2] & 0x01) != 0;
        // The IK object: at 9 where its id is, at 10-11 which (usually the
        // stack object: the espresso machine whose lever a hand reaches for).
        if (const auto ik = get(ins.operands[9], static_cast<int16_t>(ins.operand16(10)), f, me); ik && *ik > 0) step.ik_object = *ik;
        // With flag 0x01 in operand 8 the stack object plays its half: the
        // object list's (adults' 0x81 with 0x86, children's 0x82 with 0x192)
        // animation of the same name, "o2a-" for "a2o-". (SimPE's PJSE reads
        // that flag as "flip flag in temp 3", above; the pairing keys off
        // it because the scripts that set it are the ones with an object
        // half.) Not the entry at the same place: the lists don't line up
        // (a dining chair's get-in is 31 in its Sim list and 11 in its
        // object list, where 31 is "scoot out", which left every chair out).
        const uint16_t object_table = table == 0x81 ? 0x86 : table == 0x82 ? 0x192 : 0;
        const std::string& s = step.sim_animation;
        if ((ins.operands[8] & 0x01) && object_table && found_in && s.size() > 4 && s[1] == '2' && s[3] == '-') {
            const std::string want = std::string("o2") + s[0] + s.substr(3);
            auto same = [](std::string_view a, std::string_view b) {
                return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                    return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
                });
            };
            for (uint16_t i = 0, misses = 0; i < 512 && misses < 16; ++i) {
                std::string o = names(found_in, object_table, i);
                misses = o.empty() ? misses + 1 : 0;
                if (!same(o, want)) continue;
                step.object_animation = std::move(o);
                step.object = f.stack_object;
                break;
            }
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
    // A shared (semi-global) list holds "." where each object's own list
    // names the animation: the animated object's own lists come first, and
    // "." means look further.
    const VmObject* animated = m_objects(*object);
    for (uint32_t g : {animated ? animated->private_group : 0u, f.group, f.private_group, f.semi_group, animated ? animated->semi_group : 0u}) {
        if (!g) continue;
        step.object_animation = names(g, 0x86, static_cast<uint16_t>(index));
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
    ++m_thread->animations;
    Wait w;
    w.kind = WaitKind::Animate;
    w.animation = std::move(*step);
    // The script the animation's events call (operand bytes 4-5; 0 for none).
    if (sim) w.event_tree = ins.operand16(4);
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
    // Its arguments: written out (operand 2 flags 0x30), else the temps.
    std::vector<int16_t> args;
    if (ins.operands[2] & 0x30) {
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

SimAntics::Step SimAntics::run_functional_tree(const BehaviorInstruction& ins, std::vector<Frame>& stack)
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
    std::vector<int16_t> args;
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
        const float d = distance(me.id, id, levels).value_or(50.0f);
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
