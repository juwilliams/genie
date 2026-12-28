#include "test_framework.h"

#include "content/behavior.h"
#include "content/dbpf.h"
#include "content/object_interactions.h"
#include "content/resource_index.h"
#include "content/simantics.h"

#include <cstring>
#include <map>
#include <set>
#include <vector>

using namespace genie;

namespace {

void at32(std::vector<uint8_t>& v, size_t at, uint32_t x)
{
    if (v.size() < at + 4) v.resize(at + 4);
    for (int i = 0; i < 4; ++i) v[at + static_cast<size_t>(i)] = static_cast<uint8_t>(x >> (8 * i));
}
void add16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(static_cast<uint8_t>(x)); v.push_back(static_cast<uint8_t>(x >> 8)); }

// An uncompressed DBPF 1.1 package holding the given resources.
std::vector<uint8_t> package_of(const std::vector<std::pair<ResourceKey, std::vector<uint8_t>>>& resources)
{
    std::vector<uint8_t> f(96, 0);
    std::memcpy(f.data(), "DBPF", 4);
    at32(f, 4, 1);
    at32(f, 8, 1);
    at32(f, 0x20, 7);
    std::vector<std::pair<uint32_t, uint32_t>> places;
    for (const auto& [key, data] : resources) {
        places.emplace_back(static_cast<uint32_t>(f.size()), static_cast<uint32_t>(data.size()));
        f.insert(f.end(), data.begin(), data.end());
    }
    const uint32_t index = static_cast<uint32_t>(f.size());
    for (size_t i = 0; i < resources.size(); ++i) {
        const ResourceKey& k = resources[i].first;
        for (uint32_t x : {k.type, k.group, k.instance, places[i].first, places[i].second}) at32(f, f.size(), x);
    }
    const uint32_t count = static_cast<uint32_t>(resources.size());
    at32(f, 0x24, count);
    at32(f, 0x28, index);
    at32(f, 0x2C, count * 20);
    at32(f, 0x3C, 1);
    return f;
}

struct Node {
    uint16_t opcode;
    uint16_t on_true, on_false;
    std::vector<uint8_t> operands;
};

// A behaviour script: wide (0x8007) or byte-target (0x8005) instructions.
std::vector<uint8_t> script(const char* name, uint16_t format, uint8_t args, uint8_t locals, const std::vector<Node>& code)
{
    std::vector<uint8_t> d(64, 0);
    std::memcpy(d.data(), name, std::strlen(name));
    add16(d, format);
    add16(d, static_cast<uint16_t>(code.size()));
    d.push_back(0);
    d.push_back(args);
    d.push_back(locals);
    d.push_back(0);
    at32(d, d.size(), 0);
    for (const Node& n : code) {
        add16(d, n.opcode);
        if (format >= 0x8007) {
            add16(d, n.on_true);
            add16(d, n.on_false);
        } else {
            d.push_back(static_cast<uint8_t>(n.on_true));
            d.push_back(static_cast<uint8_t>(n.on_false));
        }
        d.push_back(0); // node version
        std::vector<uint8_t> ops = n.operands;
        ops.resize(16, 0);
        d.insert(d.end(), ops.begin(), ops.end());
    }
    return d;
}

// Expression operands: lhs, rhs, signed, operator, lhs source, rhs source.
std::vector<uint8_t> expression(uint16_t lhs, uint16_t rhs, uint8_t op, uint8_t lhs_source, uint8_t rhs_source)
{
    return {static_cast<uint8_t>(lhs), static_cast<uint8_t>(lhs >> 8), static_cast<uint8_t>(rhs), static_cast<uint8_t>(rhs >> 8), 0, op,
        lhs_source, rhs_source};
}

constexpr uint8_t kGreater = 0, kEquals = 2, kAssign = 5;
constexpr uint8_t kLiteral = 7, kParam = 9, kLocal = 25, kConstant = 26, kMyData = 3;
constexpr uint16_t T = BehaviorInstruction::kReturnTrue, F = BehaviorInstruction::kReturnFalse;
constexpr uint32_t kGroup = 0x7F001234;

} // namespace

TEST_CASE("behaviour scripts and constants parse, old byte targets included")
{
    std::string error;
    const auto wide = Behavior::parse(script("Wide", 0x8007, 1, 2, {{0x0002, 1, F, expression(0, 1, kEquals, kParam, kLiteral)}, {0x0002, T, F, {}}}), error);
    CHECK(wide.has_value());
    CHECK(wide->name == "Wide");
    CHECK(wide->arg_count == 1);
    CHECK(wide->local_count == 2);
    CHECK(wide->code.size() == 2);
    CHECK(wide->code[0].on_true == 1);
    CHECK(wide->code[0].on_false == F);
    CHECK(wide->code[0].operand16(2) == 1);
    // Byte targets: 0xFD error, 0xFE true, 0xFF false.
    const auto narrow = Behavior::parse(script("Narrow", 0x8005, 0, 0, {{0x0002, 0xFE, 0xFF, {}}, {0x0002, 0xFD, 0, {}}}), error);
    CHECK(narrow.has_value());
    CHECK(narrow->code[0].on_true == T);
    CHECK(narrow->code[0].on_false == F);
    CHECK(narrow->code[1].on_true == BehaviorInstruction::kError);
    CHECK(narrow->code[1].on_false == 0);
    // Cut short, it is refused.
    auto cut = script("Cut", 0x8007, 0, 0, {{0x0002, T, F, {}}});
    cut.resize(cut.size() - 5);
    CHECK(!Behavior::parse(cut, error).has_value());

    std::vector<uint8_t> bcon(64, 0);
    std::memcpy(bcon.data(), "Tuning", 6);
    bcon.push_back(3);
    bcon.push_back(0);
    for (uint16_t v : {7, 0xFFFF, 300}) add16(bcon, v);
    const auto constants = BehaviorConstants::parse(bcon, error);
    CHECK(constants.has_value());
    CHECK(constants->values.size() == 3);
    CHECK(constants->values[1] == -1);
    CHECK(constants->values[2] == 300);
}

TEST_CASE("the script interpreter runs expressions, calls and constants, and owns up to what it can't do")
{
    std::vector<uint8_t> bcon(64, 0);
    bcon.push_back(2);
    bcon.push_back(0);
    add16(bcon, 10);
    add16(bcon, 4);

    // Global 0x100: local0 := param0; true when local0 > 3.
    const auto above_three = script("Above Three", 0x8007, 1, 1,
        {{0x0002, 1, F, expression(0, 0, kAssign, kLocal, kParam)}, {0x0002, T, F, expression(0, 3, kGreater, kLocal, kLiteral)}});
    // Private 0x1000: calls 0x100 with the literal argument 5.
    const auto calls_with_five = script("Five", 0x8007, 0, 0, {{0x0100, T, F, {5, 0, 0, 0, 0, 0, 0, 0}}});
    // Private 0x1001: calls 0x100 with 2, in a byte-target script.
    const auto calls_with_two = script("Two", 0x8005, 0, 0, {{0x0100, 0xFE, 0xFF, {2, 0, 0, 0, 0, 0, 0, 0}}});
    // Private 0x1002: my data 3 == constant (table 0 key 1, the private BCON 0x1000).
    const auto data_matches = script("Data", 0x8007, 0, 0, {{0x0002, T, F, expression(3, 1, kEquals, kMyData, kConstant)}});
    // Private 0x1003: a primitive the interpreter doesn't know.
    const auto unknown_prim = script("Odd", 0x8007, 0, 0, {{0x00EE, T, F, {}}});
    // Private 0x1005: the next object of GUID 0xABCD1234 after the stack
    // object, then true when that is object 5.
    const auto next_of_type = script("Next", 0x8007, 0, 0,
        {{0x001F, 1, F, {0x34, 0x12, 0xCD, 0xAB, 0x04}}, {0x0002, T, F, expression(0, 5, kEquals, 10 /* stack object id */, kLiteral)}});
    // Private 0x1004: loops forever.
    const auto loops = script("Loop", 0x8007, 0, 0, {{0x0002, 0, 0, expression(0, 0, kEquals, kLiteral, kLiteral)}});

    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({
                                            {ResourceKey{type_ids::Behavior, group_ids::GlobalBehavior, 0x100, 0}, above_three},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, calls_with_five},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, calls_with_two},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1002, 0}, data_matches},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1003, 0}, unknown_prim},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1004, 0}, loops},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1005, 0}, next_of_type},
                                            {ResourceKey{type_ids::BehaviorConstants, kGroup, 0x1000, 0}, bcon},
                                        }),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);

    VmObject me, owner;
    me.id = 1;
    me.data.assign(20, 0);
    owner.id = 2;
    owner.private_group = kGroup;
    VmObject lamp, chair;
    lamp.id = 4;
    lamp.guid = 0x11111111;
    chair.id = 5;
    chair.guid = 0xABCD1234;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &owner}, {4, &lamp}, {5, &chair}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });

    const int16_t args[] = {9};
    CHECK(vm.run(0x100, me, owner, 2, args) == SimAntics::Result::True);
    CHECK(vm.run(0x1000, me, owner, 2) == SimAntics::Result::True);
    CHECK(vm.run(0x1001, me, owner, 2) == SimAntics::Result::False);
    CHECK(vm.run(0x1002, me, owner, 2) == SimAntics::Result::False);
    me.data[3] = 4;
    CHECK(vm.run(0x1002, me, owner, 2) == SimAntics::Result::True);
    CHECK(vm.run(0x1003, me, owner, 2) == SimAntics::Result::Unknown);
    CHECK(!vm.unknown_reason().empty());
    CHECK(vm.run(0x1004, me, owner, 2) == SimAntics::Result::Unknown);
    CHECK(vm.run(0x1999, me, owner, 2) == SimAntics::Result::Unknown);
    CHECK(vm.unknown_reason().find("not found") != std::string::npos);
    vm.object_ids = {1, 2, 4, 5};
    CHECK(vm.run(0x1005, me, owner, 2) == SimAntics::Result::True);  // finds the chair past the lamp
    CHECK(vm.run(0x1005, me, owner, 5) == SimAntics::Result::False); // nothing after it
}

TEST_CASE("menu entries keep each interaction's check script")
{
    std::vector<InteractionEntry> entries(3);
    entries[0].action = 0x1000; entries[0].guard = 0x1001; entries[0].flags = 0x0C00; entries[0].name_index = 0;
    entries[1].action = 0x1002; entries[1].guard = 0;      entries[1].flags = 0x0C00; entries[1].name_index = 0;
    entries[2].action = 0x1003; entries[2].guard = 0x1004; entries[2].flags = 0x8C00; entries[2].name_index = 1;
    StringTable names;
    for (const char* n : {"Sit", "Secret"}) names.entries.push_back({1, n, {}});
    const auto menu = menu_entries(entries, names, 'a');
    CHECK(menu.size() == 2); // both "Sit"s, not the hidden one
    CHECK(menu[0].guard == 0x1001);
    CHECK(menu[1].action == 0x1002);
    CHECK(menu_names(entries, names, 'a').size() == 1);

    // A placeholder's names come from its check; without one it's a cheat.
    names.entries[1].value = "*Dynamic Menu";
    entries[2].flags = 0x0C00;
    CHECK(menu_entries(entries, names, 'a').size() == 3);
    CHECK(menu_entries(entries, names, 'a').back().named_by_check);
    CHECK(menu_names(entries, names, 'a').size() == 1);
    entries[2].guard = 0;
    CHECK(menu_entries(entries, names, 'a').size() == 2);
}

TEST_CASE("a menu leaves out what isn't for the Sim's age")
{
    genie::InteractionEntry e;
    e.flags = genie::InteractionEntry::kNoChildren | genie::InteractionEntry::kElders | genie::InteractionEntry::kTeens; // serving dinner
    CHECK(e.offered_to('a') && e.offered_to('e') && e.offered_to('t') && !e.offered_to('c') && !e.offered_to('p'));
    e.flags = genie::InteractionEntry::kNoAdults; // homework
    CHECK(!e.offered_to('a') && e.offered_to('c'));
    CHECK(e.offered_to(0));
}

TEST_CASE("planning an interaction lists its animations, through what it can't run yet")
{
    // Private 0x1000: an unknown primitive (taken to succeed), Animate Object
    // index 1 on the stack object, then Animate Sim index 0 with the object's
    // half (operand 8 flag 0x01), then a call to 0x1001 with literal 1.
    const auto action = script("Do It", 0x8007, 0, 0,
        {{0x00EE, 1, F, {}},
            {0x0069, 2, F, {1, 0, 0, 0xC0 /* backwards, on its own */, 0, 0, 10 /* stack object id */, 0}},
            {0x006A, 3, F, {0, 0, 0, 0x20, 0, 0, 0x81, 0, 0x01}},
            {0x1001, T, F, {7, 1, 0, 7, 0, 0, 7, 0, 0, 7, 0, 0, 1}}});
    // Private 0x1001: Animate Sim with the index in parameter 0 (flag 0x04).
    const auto by_index = script("By Index", 0x8007, 1, 0, {{0x006A, T, F, {0, 0, 0x04, 0x20, 0, 0, 0x81, 0, 0}}});
    // Private 0x1002: loops on one animation forever.
    const auto forever = script("Loop", 0x8007, 0, 0,
        {{0x006A, 1, 1, {2, 0, 0, 0x20, 0, 0, 0x81, 0, 0}}, {0x0002, 0, 0, expression(0, 0, kEquals, kLiteral, kLiteral)}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, action},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, by_index},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1002, 0}, forever},
                                        }),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, owner;
    me.id = 1;
    owner.id = 2;
    owner.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &owner}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    const std::map<uint16_t, std::vector<std::string>> lists{
        {0x81, {"a2o-thing-start", "a2o-thing-use", "a2o-thing-loop"}}, {0x86, {"o2a-thing-start", "o-thing-open"}}};
    auto names = [&](uint32_t group, uint16_t table, uint16_t i) -> std::string {
        if (group != kGroup) return {};
        auto it = lists.find(table);
        return it != lists.end() && i < it->second.size() ? it->second[i] : std::string{};
    };
    auto plan = vm.plan(0x1000, me, owner, 2, names);
    CHECK(plan.complete);
    CHECK(plan.assumed == 1);
    CHECK(plan.steps.size() == 3);
    if (plan.steps.size() == 3) {
        CHECK(plan.steps[0].sim_animation.empty());
        CHECK(plan.steps[0].object_animation == "o-thing-open");
        CHECK(plan.steps[0].backwards && plan.steps[0].on_its_own);
        CHECK(!plan.steps[1].backwards && !plan.steps[1].on_its_own);
        CHECK(plan.steps[1].sim_animation == "a2o-thing-start");
        CHECK(plan.steps[1].object_animation == "o2a-thing-start");
        CHECK(plan.steps[2].sim_animation == "a2o-thing-use");
        CHECK(plan.steps[2].object_animation.empty());
    }
    auto looped = vm.plan(0x1002, me, owner, 2, names, 4);
    CHECK(!looped.complete);
    CHECK(looped.steps.size() == 4);
    // Checks still refuse to guess.
    CHECK(vm.run(0x1000, me, owner, 2) == SimAntics::Result::Unknown);
}

TEST_CASE("Sims' relationships come from the neighbourhood's SREL records, by neighbor id")
{
    // A Sim description (version 0x20): person data, then its instance and GUID.
    auto description = [](uint16_t instance, uint32_t guid) {
        std::vector<uint8_t> d(0x0C + 170 * 2, 0);
        at32(d, 4, 0x20);
        add16(d, instance);
        at32(d, d.size(), guid);
        return d;
    };
    // A relationship: version, count, then daily, state bits, lifetime.
    auto relationship = [](int32_t daily, int32_t bits, int32_t lifetime) {
        std::vector<uint8_t> d;
        for (int32_t v : {2, 3, daily, bits, lifetime}) at32(d, d.size(), static_cast<uint32_t>(v));
        return d;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({
                                            {ResourceKey{type_ids::SimDescription, 0xFFFFFFFF, 7, 0}, description(7, 0xAAAA0001)},
                                            {ResourceKey{type_ids::SimDescription, 0xFFFFFFFF, 9, 0}, description(9, 0xAAAA0002)},
                                            {ResourceKey{type_ids::SimRelationship, 0xFFFFFFFF, 7u << 16 | 9u, 0}, relationship(44, -32768 | 0x10, 60)},
                                            {ResourceKey{type_ids::SimRelationship, 0xFFFFFFFF, 9u << 16 | 7u, 0}, relationship(-20, 0, 5)},
                                        }),
        error);
    CHECK(pkg.has_value());
    const auto ids = load_neighbor_ids(*pkg);
    CHECK(ids.size() == 2);
    CHECK(ids.at(0xAAAA0001) == 7);
    CHECK(ids.at(0xAAAA0002) == 9);
    const auto rels = load_relationships(*pkg);
    CHECK(rels.at(7).size() == 1);
    CHECK(rels.at(7)[0].first == 9);
    CHECK(rels.at(7)[0].second.daily == 44);
    CHECK(rels.at(7)[0].second.lifetime == 60);
    CHECK(rels.at(7)[0].second.flags == 0x8010);
    CHECK(rels.at(9)[0].second.daily == -20);
}

TEST_CASE("a live interaction waits for its animations and idling, and winds down when asked to stop")
{
    // Private 0x1000: Animate Sim 0, then idle until asked to stop (Idle for
    // Input loops back on true unless my data 8 has the "notified" flag),
    // then Animate Sim 1 (the get-out) and true.
    const auto action = script("Use", 0x8007, 0, 0,
        {{0x006A, 1, F, {0, 0, 0, 0x20, 0, 0, 0x81, 0, 0}},
            {0x0011, 2, F, {}},
            {0x0002, 3, 1, {8, 0, 7, 0, 0, 8 /* flag set? */, kMyData, kLiteral}},
            {0x006A, 4, F, {1, 0, 0, 0x20, 0, 0, 0x81, 0, 0}},
            {0x0000, T, F, {0, 0}}}); // sleep for parameter 0's ticks
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, action}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, owner;
    me.id = 1;
    me.data.assign(20, 0);
    owner.id = 2;
    owner.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &owner}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    auto t = vm.start(0x1000, me, owner, 2);
    // No text lists in this package: the animations have no names, so the
    // thread goes straight to idling.
    CHECK(!t.done);
    CHECK(t.wait.kind == SimAntics::WaitKind::Idle);
    for (int i = 0; i < 5; ++i) {
        vm.finish_wait(t, true);
        CHECK(!t.done);
        CHECK(t.wait.kind == SimAntics::WaitKind::Idle);
    }
    t.interrupted = true;
    vm.finish_wait(t, true);
    CHECK((me.data[8] & 0x40) != 0);
    // Then the sleep: a wait of ticks, and done after it.
    CHECK(!t.done);
    CHECK(t.wait.kind == SimAntics::WaitKind::Ticks);
    vm.finish_wait(t, true);
    CHECK(t.done);
    CHECK(t.result);
    CHECK(t.error.empty());
}

TEST_CASE("a menu text comes from the list the check names, and a check leaves the running script's findings alone")
{
    // Make Action String: entry 1 (operand 4) of list 0x12E; 0x04 in operand
    // 2 is the global scripts'.
    auto offer = [](uint8_t flags) { return std::vector<uint8_t>{0, 0, flags, 0, 1}; };
    auto texts = [](const std::string& text) {
        std::vector<uint8_t> d(64, 0);
        add16(d, 0xFFFD);
        add16(d, 1);
        d.push_back(1);
        d.insert(d.end(), text.begin(), text.end());
        d.insert(d.end(), {0, 0});
        return d;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, script("Global", 0x8007, 0, 0, {{0x0032, T, F, offer(0x04)}})},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, script("Own", 0x8007, 0, 0, {{0x0032, T, F, offer(0)}})},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1002, 0}, script("Is it 5", 0x8007, 1, 0, {{0x0002, T, F, expression(0, 5, kEquals, kParam, kLiteral)}})},
                                            {ResourceKey{type_ids::TextList, kGroup, 0x12E, 0}, texts("Snuggle")},
                                            {ResourceKey{type_ids::TextList, group_ids::GlobalBehavior, 0x12E, 0}, texts("Sit")}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, sofa;
    me.id = 1, sofa.id = 2;
    me.person = true;
    sofa.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &sofa}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    CHECK(vm.run(0x1001, me, sofa, 2) == SimAntics::Result::True);
    CHECK(vm.action_strings.size() == 1 && vm.action_strings[0].name == "Snuggle");
    vm.action_strings.clear();
    CHECK(vm.run(0x1000, me, sofa, 2) == SimAntics::Result::True);
    CHECK(vm.action_strings.size() == 1 && vm.action_strings[0].name == "Sit");

    me.temps[0] = 7;
    const std::array<int16_t, 1> five{5}, six{6};
    CHECK(vm.check(kGroup, 0x1002, me, five) == SimAntics::Result::True);
    CHECK(vm.check(kGroup, 0x1002, me, six) == SimAntics::Result::False);
    CHECK(me.temps[0] == 7);
    CHECK(vm.action_strings.size() == 1);
}

TEST_CASE("a held thing is put in the slot in temp 0, or in the one the instruction names")
{
    // Reach/Put, mode 1 (operand 10), into the stack object: with flag 0x01
    // of operand 9 where temp 0 says, else in operand 6's slot.
    auto put = [](uint8_t flags) {
        std::vector<uint8_t> o(16, 0);
        o[3] = 0x0A;
        o[9] = flags;
        o[10] = 1;
        return o;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, script("Table", 0x8007, 0, 0, {{0x0074, T, F, put(0x01)}})},
                                            {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, script("Phone", 0x8007, 0, 0, {{0x0074, T, F, put(0x04)}})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, holder, handset;
    me.id = 1, holder.id = 2, handset.id = 3;
    me.person = true;
    holder.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &holder}, {3, &handset}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    for (const auto& [tree, slot] : {std::pair<uint16_t, size_t>{0x1000, 4}, {0x1001, 0}}) {
        me.slot_contents = {3};
        holder.slot_contents.assign(8, 0);
        handset.container = 1;
        me.temps[0] = 4;
        CHECK(vm.start(tree, me, holder, 2).done);
        CHECK(handset.container == 2);
        CHECK(holder.slot_contents.size() > slot);
        CHECK(holder.slot_contents[slot] == 3);
    }
}

TEST_CASE("a dish made hidden shows, food and all, once a Sim takes it")
{
    // Reach/Put, mode 0, of the stack object: a Sim's own helping, which
    // left hidden was thrown away with its bowl rather than washed up.
    const auto take = script("Take", 0x8007, 0, 0, {{0x0074, T, F, {0, 0, 0, 0x0A, 0, 0, 0, 0, 0, 4, 0, 0, 0, 1, 0, 0}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, take}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    constexpr size_t kHiddenFlags = 34;
    VmObject me, bowl, cereal;
    me.id = 1, bowl.id = 2, cereal.id = 3;
    me.person = true;
    bowl.private_group = kGroup;
    bowl.data.assign(40, 0);
    cereal.data.assign(40, 0);
    bowl.data[kHiddenFlags] = 1;
    cereal.data[kHiddenFlags] = 3; // its other flags stay
    bowl.slot_contents = {3};
    cereal.container = 2;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &bowl}, {3, &cereal}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    CHECK(vm.start(0x1000, me, bowl, 2).done);
    CHECK(bowl.container == 1);
    CHECK(bowl.data[kHiddenFlags] == 0);
    CHECK(cereal.data[kHiddenFlags] == 2);
}

TEST_CASE("serving a table walks to each place, or stands as the game has it")
{
    // Tables' "CT - Serve - Serve to Slot Num" goes to any routing slot
    // (its instruction 1) and puts the plate down in parameter 0's place.
    constexpr uint32_t kTables = 0x7F7234D0;
    const auto serve = script("Serve", 0x8007, 1, 0,
        {{0x0002, 1, F, expression(0, 0, kAssign, kLocal, kParam)}, {0x002D, T, F, {5, 0, 1, 0, 0, 0, 0, 0}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kTables, 0x2018, 0}, serve}, {ResourceKey{type_ids::Behavior, kTables, 0x2019, 0}, serve}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    const Behavior* changed = library.behavior(kTables, 0x2018);
    const Behavior* other = library.behavior(kTables, 0x2019);
    CHECK(changed && other);
    CHECK(changed->code.size() == 3);
    CHECK(changed->code[1].operand16(0) == 0); // the parameter
    CHECK(changed->code[1].on_false == 2);
    CHECK(changed->code[2].operand16(0) == 5); // as it was
    CHECK(changed->code[2].on_true == T && changed->code[2].on_false == F);
    CHECK(other->code.size() == 2);
}

TEST_CASE("stopping an object's animations leaves its user's overlays on")
{
    // Animate Stop, every animation (operand 7: 3): of the stack object (a
    // pastry bitten into), then of the Sim running the script.
    const auto bite = script("Bite", 0x8007, 0, 0, {{0x006C, T, F, {0, 0, 0, 0x0A, 0, 0, 0x86, 3}}});
    const auto rise = script("Rise", 0x8007, 0, 0, {{0x006C, T, F, {0, 0, 0, kMyData, 11, 0, 0x86, 3}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, bite}, {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, rise}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, pastry;
    me.id = 1;
    me.person = true;
    me.data.assign(20, 0);
    me.data[11] = 1; // its own object id
    pastry.id = 2;
    pastry.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &pastry}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    std::vector<int16_t> stopped;
    vm.stop_overlay = [&](int16_t sim, const std::string&) { stopped.push_back(sim); };
    CHECK(vm.start(0x1000, me, pastry, 2).done);
    CHECK(stopped.empty());
    CHECK(vm.start(0x1001, me, pastry, 2).done);
    CHECK(stopped == std::vector<int16_t>{1});
}

TEST_CASE("Dialog's text notifications reach the tray with their strings, and the script keeps their id")
{
    // Private 0x1000: show a Sim notification (style 0) of private string 1,
    // its id into temp 2; change it to string 2; take it down; true.
    auto dialog = [](uint8_t kind, uint8_t message) {
        std::vector<uint8_t> o(16, 0);
        o[2] = message;   // the message, 1-based
        o[5] = kind;      // 8 show, 9 stop, 10 modify
        o[7] = 2 << 4;    // the temp with the notification's id
        o[12] = 0;        // TNS style: a Sim
        return o;
    };
    const auto code = script("Chat", 0x8007, 0, 0,
        {{0x0024, 1, F, dialog(0x08, 1)}, {0x0024, 2, F, dialog(0x0A, 2)}, {0x0024, T, F, dialog(0x09, 0)}});
    // STR# 0x12D: two US English strings.
    std::vector<uint8_t> strings(64, 0);
    add16(strings, 0xFFFD);
    add16(strings, 2);
    for (const char* s : {"$Me says hello", "Goodbye"}) {
        strings.push_back(1);
        strings.insert(strings.end(), s, s + std::strlen(s) + 1);
        strings.push_back(0);
    }
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code},
                                                    {ResourceKey{type_ids::TextList, kGroup, 0x12D, 0}, strings}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, owner;
    me.id = 1;
    owner.id = 2;
    owner.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &owner}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    std::vector<SimAntics::Notification> seen;
    vm.notify = [&](const SimAntics::Notification& n) {
        seen.push_back(n);
        return n.kind == SimAntics::Notification::Kind::Show ? 7 : n.id;
    };
    auto t = vm.start(0x1000, me, owner, 2);
    CHECK(t.done);
    CHECK(t.result);
    CHECK(seen.size() == 3);
    if (seen.size() == 3) {
        CHECK(seen[0].kind == SimAntics::Notification::Kind::Show);
        CHECK(seen[0].text == "$Me says hello"); // tokens are filled in by the lot
        CHECK(seen[0].style == 0);
        CHECK(seen[0].me == 1);
        CHECK(seen[1].kind == SimAntics::Notification::Kind::Modify);
        CHECK(seen[1].id == 7);
        CHECK(seen[1].text == "Goodbye");
        CHECK(seen[2].kind == SimAntics::Notification::Kind::Stop);
        CHECK(seen[2].id == 7);
    }
    CHECK(me.temps[2] == 7);
}

TEST_CASE("what is left in something taken away goes with it, unless it was moved")
{
    ResourceIndex index;
    BehaviorLibrary library(index);
    // A plate with a pastry (which has a crumb on it) and a fork; a table.
    std::map<int16_t, VmObject> objects;
    for (int16_t id : {1, 2, 3, 4, 5}) objects[id].id = id;
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : &it->second;
    });
    vm.object_ids = {1, 2, 3, 4, 5};
    vm.remove_object = [&](int16_t id) { objects.erase(id); };
    vm.contain(2, 1, 0);
    vm.contain(3, 2, 0);
    vm.contain(4, 1, 1);
    vm.take_away(1);
    CHECK(!objects.count(1));
    CHECK(objects.count(2)); // (until the script that asked has run on)
    vm.contain(4, 5, 0);
    vm.finish_removals();
    CHECK(!objects.count(2));
    CHECK(!objects.count(3));
    CHECK(objects.count(4));
    CHECK((vm.object_ids == std::vector<int16_t>{4, 5}));
}

TEST_CASE("the food dialog waits for the player, and its answer is the units in temp 0")
{
    std::vector<uint8_t> food(16, 0);
    food[5] = 0x0E; // the food dialog, its amounts in locals 0-3
    const auto code = script("Buy", 0x8007, 0, 4, {{0x0024, T, F, food}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, stand;
    me.id = 1;
    stand.id = 2;
    stand.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &stand}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    // Nobody to ask: answered at once.
    CHECK(vm.start(0x1000, me, stand, 2).done);

    vm.asks_player = [](int16_t sim) { return sim == 1; };
    auto bought = vm.start(0x1000, me, stand, 2);
    CHECK(!bought.done);
    CHECK(bought.wait.kind == SimAntics::WaitKind::Food);
    me.temps[0] = 30;
    vm.finish_wait(bought, true);
    CHECK(bought.done);
    CHECK(bought.result);
    CHECK(me.temps[0] == 30);

    auto cancelled = vm.start(0x1000, me, stand, 2);
    vm.finish_wait(cancelled, false);
    CHECK(cancelled.done);
    CHECK(!cancelled.result);
}

namespace {
std::vector<uint8_t> english_strings(std::initializer_list<const char*> texts)
{
    std::vector<uint8_t> out(64, 0);
    add16(out, 0xFFFD);
    add16(out, static_cast<uint16_t>(texts.size()));
    for (const char* s : texts) {
        out.push_back(1);
        out.insert(out.end(), s, s + std::strlen(s) + 1);
        out.push_back(0);
    }
    return out;
}
} // namespace

TEST_CASE("a Dialog's question waits for the player: Yes is true, No and Cancel are false with their number")
{
    std::vector<uint8_t> job(16, 0);
    job[2] = 1; // the message, its buttons (3, 4, 0) and title (6), 1-based
    job[3] = 2;
    job[4] = 3;
    job[0] = 4;
    job[5] = 2; // Yes, No, Cancel
    job[6] = 5;
    const auto code = script("Offer", 0x8007, 0, 0, {{0x0024, T, F, job}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code},
            {ResourceKey{type_ids::TextList, kGroup, 0x12D, 0}, english_strings({"Want it?", "Take Job", "Look Again", "End Search", "Job Finder"})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, computer;
    me.id = 1;
    computer.id = 2;
    computer.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &computer}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    vm.asks_player = [](int16_t sim) { return sim == 1; };
    for (int button = 0; button < 3; ++button) {
        auto offered = vm.start(0x1000, me, computer, 2);
        CHECK(!offered.done);
        CHECK(offered.wait.kind == SimAntics::WaitKind::Question);
        CHECK(offered.wait.question && offered.wait.question->text == "Want it?");
        CHECK(offered.wait.title == "Job Finder");
        CHECK(offered.wait.buttons == (std::vector<std::string>{"Take Job", "Look Again", "End Search"}));
        me.temps[0] = 9;
        vm.answer_question(offered, button);
        CHECK(offered.done);
        CHECK(offered.result == (button == 0));
        if (button > 0) CHECK(me.temps[0] == button - 1);
    }
}

TEST_CASE("an overlay that ran out tells its script it gives way, then that it ended")
{
    // The dance's: 9997 is where the next move is started; both here are
    // kept, the first in temp 0 and the last in temp 1.
    std::vector<uint8_t> dance(16, 0);
    dance[4] = 0x01; // its events' script, 0x1001
    dance[5] = 0x10;
    dance[6] = 0x03; // the Sim: my object id
    dance[7] = 11;
    dance[9] = 0x81;
    const auto code = script("Dance", 0x8007, 0, 0, {{0x006B, T, F, dance}});
    const auto heard = script("Heard", 0x8007, 5, 0,
        {{0x0002, 1, F, {0, 0, 1, 0, 0, 5, 8, 8}}, {0x0002, T, F, {1, 0, 0, 0, 0, 5, 8, 9}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code},
                                                    {ResourceKey{type_ids::Behavior, kGroup, 0x1001, 0}, heard},
                                                    {ResourceKey{type_ids::TextList, kGroup, 0x81, 0}, english_strings({"a-soloDance"})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, stereo;
    me.id = 1;
    me.person = true;
    me.data.assign(20, 0);
    me.data[11] = 1;
    stereo.id = 2;
    stereo.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &stereo}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    std::string laid;
    vm.overlay = [&](int16_t, const SimAntics::SimOverlay& o) { laid = o.animation; };
    CHECK(vm.start(0x1000, me, stereo, 2).done);
    CHECK(laid == "a-soloDance");
    vm.overlay_ran_out(1, "a-solodance");
    CHECK(me.temps[0] == 9997);
    CHECK(me.temps[1] == 9999);
}

TEST_CASE("operator 21 copies both halves of a GUID")
{
    // My person data 89 and 90 (the career) from the stack object's definition 14 and 15.
    const auto code = script("Hire", 0x8007, 0, 0, {{0x0002, T, F, {89, 0, 14, 0, 0, 21, 18, 21}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, career;
    me.id = 1;
    me.person_data.assign(100, 0);
    career.id = 2;
    career.private_group = kGroup;
    career.definition[14] = 0x1234;
    career.definition[15] = 0x5678;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &career}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    CHECK(vm.start(0x1000, me, career, 2).done);
    CHECK(me.person_data[89] == 0x1234);
    CHECK(me.person_data[90] == 0x5678);
}

TEST_CASE("a second pile of ashes isn't made where one lies, unless the thing says it shares its place")
{
    constexpr uint32_t kAshes = 0x6E3C6330;
    std::vector<uint8_t> make(16, 0);
    for (int i = 0; i < 4; ++i) make[static_cast<size_t>(i)] = static_cast<uint8_t>(kAshes >> (8 * i));
    make[4] = 8; // below the object in a local
    const auto code = script("Burn", 0x8007, 0, 1, {{0x002A, T, F, make}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::map<int16_t, VmObject> objects;
    objects[1].id = 1;
    objects[1].private_group = kGroup;
    objects[1].person = true;
    std::map<int16_t, SimAntics::Place> places{{1, {2.5f, 2.5f, 0}}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : &it->second;
    });
    vm.object_ids = {1};
    int16_t next = 10, flags = 0;
    vm.where = [&](int16_t id) -> std::optional<SimAntics::Place> {
        auto it = places.find(id);
        return it == places.end() ? std::nullopt : std::optional(it->second);
    };
    vm.create_object = [&](uint32_t guid, int16_t) -> std::optional<int16_t> {
        VmObject& o = objects[next];
        o.id = next;
        o.guid = guid;
        o.data.assign(16, 0);
        o.data[8] = flags;
        return next++;
    };
    vm.place_object = [&](int16_t id, SimAntics::Put, int16_t) {
        places[id] = places[1];
        return true;
    };
    vm.remove_object = [&](int16_t id) {
        objects.erase(id);
        places.erase(id);
    };
    const auto made = [&] { return vm.start(0x1000, objects[1], objects[1], 1).result; };
    CHECK(made());
    CHECK(!made());
    CHECK(objects.size() == 2);
    places[1].x = 3.5f; // the next tile
    CHECK(made());
    flags = 1 << 1; // "allow object intersection"
    CHECK(made());
    CHECK(objects.size() == 4);
}

TEST_CASE("a relationship read that must exist says no and leaves the value alone")
{
    // Number 0 between the stack object and me, into temp 0.
    const std::vector<uint8_t> read{0, 1, 10, 0, 0, 3, 11, 0, 8, 0, 0, 0, 0, 0, 0, 0};
    const auto code = script("Mine?", 0x8007, 0, 0, {{0x001A, T, F, read}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject clerk, till;
    clerk.id = 1;
    clerk.data.assign(16, 0);
    clerk.data[11] = 1;
    till.id = 2;
    till.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &clerk}, {2, &till}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    clerk.temps[0] = 44;
    CHECK(!vm.start(0x1000, clerk, till, 2).result);
    CHECK(clerk.temps[0] == 44);
    vm.relationships[uint64_t{2} << 32 | uint64_t{1} << 16] = 1;
    CHECK(vm.start(0x1000, clerk, till, 2).result);
    CHECK(clerk.temps[0] == 1);
}

TEST_CASE("people's tick counters count up, and stop at the most they can hold")
{
    std::unordered_map<int16_t, VmObject> objects;
    objects[1].person = true;
    objects[1].person_data.assign(256, 0);
    objects[1].person_data[SimAntics::kTickCounter] = -10;
    objects[2].person_data.assign(256, 0); // not a person
    SimAntics::count_person_ticks(objects, 25);
    CHECK(objects[1].person_data[SimAntics::kTickCounter] == 15);
    CHECK(objects[2].person_data[SimAntics::kTickCounter] == 0);
    SimAntics::count_person_ticks(objects, 32760);
    CHECK(objects[1].person_data[SimAntics::kTickCounter] == 32767);
}

TEST_CASE("effects are picked by temp 0 when asked, and stopped by the bone they're at")
{
    const std::vector<uint8_t> start{0, 10, 0, 0, 2, 0, 1, 0, 0, 0, 8, 0, 10, 0, 0, 0}; // (not entry 2: flag 0x08)
    const std::vector<uint8_t> stop{4, 10, 0, 0, 8, 0, 1, 0, 0, 0, 0, 0, 10, 0, 0, 0};
    const auto code = script("Burn", 0x8007, 0, 0, {{0x0070, 1, F, start}, {0x0070, T, F, stop}});
    const auto list = [](std::initializer_list<std::string_view> entries) {
        std::vector<uint8_t> d(64, 0);
        add16(d, 0xFFFD);
        add16(d, static_cast<uint16_t>(entries.size()));
        for (std::string_view e : entries) {
            d.push_back(1); // US English
            d.insert(d.end(), e.begin(), e.end());
            d.insert(d.end(), {0, 0});
        }
        return d;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code},
                                            {ResourceKey{type_ids::TextList, kGroup, 0x8F, 0}, list({"fireSmall", "fireLarge", "smoke"})},
                                            {ResourceKey{type_ids::TextList, kGroup, 0x90, 0}, list({"north", "centre"})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject fire;
    fire.id = 1;
    fire.private_group = kGroup;
    SimAntics vm(library, [&](int16_t id) -> VmObject* { return id == 1 ? &fire : nullptr; });
    std::vector<std::string> seen;
    vm.effect = [&](int16_t, bool on, const std::string& name, const std::string& bone, const SimAntics::EffectShow&) { seen.push_back((on ? "+" : "-") + name + "@" + bone); };
    fire.temps[0] = 1;
    CHECK(vm.start(0x1000, fire, fire, 1).done);
    CHECK((seen == std::vector<std::string>{"+fireLarge@centre", "-@centre"}));
}

TEST_CASE("a bubble is over the head, with the picture and the time its script says")
{
    const std::vector<uint8_t> start{0, 9, 1, 0, 0, 0, 4, 0, 0, 0, 0xA9, 0, 9, 0, 0, 0}; // on param 1, picture in param 0
    const auto code = script("Burn", 0x8007, 2, 0, {{0x0070, T, F, start}});
    const auto list = [](std::initializer_list<std::string_view> entries) {
        std::vector<uint8_t> d(64, 0);
        add16(d, 0xFFFD);
        add16(d, static_cast<uint16_t>(entries.size()));
        for (std::string_view e : entries) {
            d.push_back(1); // US English
            d.insert(d.end(), e.begin(), e.end());
            d.insert(d.end(), {0, 0});
        }
        return d;
    };
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code},
                                            {ResourceKey{type_ids::TextList, kGroup, 0x8F, 0}, list({"fireSmall", "fireLarge", "smoke"})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject fire;
    fire.id = 1;
    fire.private_group = kGroup;
    SimAntics vm(library, [&](int16_t id) -> VmObject* { return id == 1 ? &fire : nullptr; });
    fire.person = true;
    SimAntics::EffectShow shown;
    std::string at;
    vm.effect = [&](int16_t, bool, const std::string& name, const std::string& bone, const SimAntics::EffectShow& show) {
        at = name + "@" + bone;
        shown = show;
    };
    fire.temps[0] = 1;
    fire.temps[3] = 300;
    const std::vector<int16_t> args{6, 1};
    CHECK(vm.start(0x1000, fire, fire, 1, args).done);
    CHECK(at == "fireLarge@hat_grip");
    CHECK(shown.picture == 6);
    CHECK(shown.ticks == 300);
}

TEST_CASE("a lot's scripts stop when it's left, and go on when they're put back")
{
    // Its main: a wait of ten ticks, then its attribute 0 is 1.
    std::string error;
    const std::vector<uint8_t> ticks{0, 0}; // param 0
    const auto code = script("Main", 0x8007, 1, 0, {{0x0000, 1, F, ticks}, {0x0002, T, F, expression(0, 1, kAssign, 0, kLiteral)}});
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::unordered_map<int16_t, VmObject> objects;
    objects[1].id = 1;
    objects[1].private_group = kGroup;
    objects[1].attributes = {0};
    SimAntics vm(library, [&](int16_t id) -> VmObject* { return objects.contains(id) ? &objects[id] : nullptr; });
    vm.object_ids = {1};
    vm.relationships[7] = 30;
    const std::vector<int16_t> args{10};
    vm.object_threads.emplace(int16_t{1}, vm.start(0x1000, objects[1], objects[1], 1, args));
    CHECK(vm.object_threads.at(1).waiting());
    vm.run_object_threads(5, {});

    SimAntics::LotRun left = vm.take_lot_run();
    CHECK(vm.object_ids.empty() && vm.relationships.empty() && vm.object_threads.empty());
    vm.run_object_threads(50, {}); // another lot, where object 1 is something else
    CHECK(objects[1].attributes[0] == 0);

    vm.put_lot_run(std::move(left));
    CHECK(vm.relationships[7] == 30);
    vm.run_object_threads(4, {});
    CHECK(objects[1].attributes[0] == 0);
    vm.run_object_threads(4, {}); // the rest of its ten
    CHECK(objects[1].attributes[0] == 1);
}

TEST_CASE("a tile of a multi-tile object is of the whole object's kind too")
{
    // Test Object Type on the stack object: is it a 0x0C28109D (the stall)?
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0},
            script("Stall?", 0x8007, 0, 0, {{0x0020, T, F, {0x9D, 0x10, 0x28, 0x0C, 0, 0, 10 /* stack object id */, 0}}})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, tile;
    me.id = 1, tile.id = 2;
    me.person = true;
    tile.private_group = kGroup;
    tile.guid = 0x1234;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &tile}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    vm.master_guid = [](const VmObject& o) { return o.definition[10] == 7 ? 0x0C28109Du : 0u; };
    CHECK(!vm.start(0x1000, me, tile, 2).result); // a one-tile object
    tile.definition[10] = 7;
    CHECK(vm.start(0x1000, me, tile, 2).result);
    tile.definition[10] = 8;
    CHECK(!vm.start(0x1000, me, tile, 2).result); // part of another kind
}

TEST_CASE("the next part of an object is found however far apart the parts' numbers are")
{
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0},
            script("Next part", 0x8007, 0, 0, {{0x001F, 1, F, {0, 0, 0, 0, 3 /* next part of the stack object */, 0, 0, 0}},
                                          {0x0002, T, F, expression(0, 0, kAssign, 0, 10 /* the stack object's id */)}})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::map<int16_t, VmObject> objects;
    for (const int16_t id : {1, 184, 185, 190, 206}) {
        objects[id].id = id;
        objects[id].private_group = kGroup;
        objects[id].definition[10] = id == 1 ? 0 : 7;
    }
    objects[1].attributes = {0};
    SimAntics vm(library, [&](int16_t id) -> VmObject* { return objects.contains(id) ? &objects[id] : nullptr; });
    vm.object_ids = {1, 184, 185, 190, 206};
    const auto next = [&](int16_t id) { return vm.start(0x1000, objects[1], objects[id], id).result ? objects[1].attributes[0] : int16_t{0}; };
    CHECK(next(185) == 190);
    CHECK(next(190) == 206);
    CHECK(next(206) == 190); // too far from the first to be sure
    // Told which belong together: 190 is another's.
    vm.whole_of = [](int16_t id) -> std::optional<int16_t> { return id == 190 ? 190 : 184; };
    CHECK(next(185) == 206);
    CHECK(next(206) == 184);
}

TEST_CASE("an animation list's entry can carry notes and name several")
{
    CHECK(animation_entry("a-react-laughStrong-start-standing(reaction)") == "a-react-laughStrong-start-standing");
    CHECK(animation_entry("a2o-snackBag-grasp, a2o-snackBag-carry(carry)") == "a2o-snackBag-grasp,a2o-snackBag-carry");
    CHECK(animation_entry("a2o-stove-fry-start ") == "a2o-stove-fry-start");
    CHECK(animation_entry(".") == ".");
    CHECK(animation_entry("").empty());
}

TEST_CASE("a Sim's career is found as an object, made when it isn't there yet")
{
    // Set to Next, kind 14, on the Sim the stack object is.
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0},
            script("Career?", 0x8007, 0, 0, {{0x001F, T, F, {0, 0, 0, 0, 0x8E, 10 /* stack object id */, 0, 0, 0}}})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::map<int16_t, VmObject> objects;
    objects[1].id = 1, objects[1].person = true;
    objects[1].private_group = kGroup;
    objects[1].person_data.assign(100, 0);
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : &it->second;
    });
    vm.object_ids = {1};
    int made = 0;
    vm.create_object = [&](uint32_t guid, int16_t) -> std::optional<int16_t> {
        ++made;
        objects[50].id = 50;
        objects[50].guid = guid;
        return int16_t{50};
    };
    CHECK(!vm.start(0x1000, objects[1], objects[1], 1).result && made == 0); // no job
    objects[1].person_data[89] = 0x5678;
    objects[1].person_data[90] = 0x1234;
    CHECK(vm.start(0x1000, objects[1], objects[1], 1).result);
    CHECK(made == 1 && objects[50].guid == 0x12345678u);
    CHECK(vm.start(0x1000, objects[1], objects[1], 1).result && made == 1); // found again
}

TEST_CASE("an object defined as a person is one to the check for a person")
{
    // Set to Next, kind 30, on the stack object: the driver of a remote control car.
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0},
            script("Person?", 0x8007, 0, 0, {{0x001F, T, F, {0, 0, 0, 0, 0x9E, 10 /* stack object id */, 0, 0, 0}}})}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::map<int16_t, VmObject> objects;
    objects[1].id = 1, objects[1].person = true, objects[1].private_group = kGroup;
    objects[2].id = 2, objects[2].private_group = kGroup;
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : &it->second;
    });
    CHECK(vm.start(0x1000, objects[1], objects[1], 1).result);
    CHECK(!vm.start(0x1000, objects[1], objects[2], 2).result);
    objects[2].definition[9] = 2; // its type
    CHECK(vm.start(0x1000, objects[1], objects[2], 2).result);
}

TEST_CASE("a routing slot every object shares is read from the globals")
{
    // Slot 1 of the globals' SLOT 0x64: two tiles or more from the object.
    std::vector<uint8_t> slots(64, 0);
    slots.insert(slots.end(), {'T', 'O', 'L', 'S', 67, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0});
    for (const float nearest : {1.0f, 2.0f}) {
        std::vector<uint8_t> item(78, 0);
        item[0] = 3; // routing
        const float farthest = 5.0f;
        std::memcpy(item.data() + 34, &nearest, 4);
        std::memcpy(item.data() + 38, &farthest, 4);
        std::memcpy(item.data() + 42, &nearest, 4);
        slots.insert(slots.end(), item.begin(), item.end());
    }
    std::string error;
    auto pkg = DbpfPackage::from_memory(
        package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0},
                        script("Walk Away", 0x8007, 0, 0, {{0x002D, T, F, {1, 0, 2 /* a shared slot */, 0}}})},
            {ResourceKey{0x534C4F54, group_ids::GlobalBehavior, 0x64, 0}, slots}}),
        error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    std::map<int16_t, VmObject> objects;
    objects[1].id = 1, objects[1].person = true, objects[1].private_group = kGroup;
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : &it->second;
    });
    const auto t = vm.start(0x1000, objects[1], objects[1], 1);
    CHECK(t.wait.kind == SimAntics::WaitKind::Route);
    CHECK(t.wait.shared);
    CHECK(t.wait.spot && t.wait.spot->min_proximity == 2.0f);
}

TEST_CASE("an animation comes from the Sim's own age's list, in the object's, the shared or the global lists as the script says")
{
    constexpr uint32_t kShared = 0x7F00AA55, kGlobals = group_ids::GlobalBehavior;
    // Entry 0 of the adults' list from the object's own list, from the shared
    // one (operand 7 is 1), then of 0x80, always global; then a social's.
    const auto code = script("Play", 0x8007, 0, 0,
        {{0x006A, 1, 1, {0, 0, 0, 0x20, 0, 0, 0x81, 0}}, {0x006A, 2, 2, {0, 0, 0, 0x20, 0, 0, 0x81, 1}},
            {0x006A, 3, 3, {0, 0, 0, 0x20, 0, 0, 0x80, 0}}, {0x006A, T, T, {0, 0, 0, 0x20, 0, 0, 0x83, 0}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, other;
    me.id = 1;
    other.id = 2;
    other.private_group = kGroup;
    other.semi_group = kShared;
    me.person = other.person = true;
    me.person_data.assign(80, 0);
    other.person_data.assign(80, 0);
    other.person_data[58] = 3; // a child
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &other}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    const std::map<std::pair<uint32_t, uint16_t>, std::string> lists{{{kGroup, 0x81}, "a2o-tub-own"}, {{kGroup, 0x8A}, "t2o-tub-own"},
        {{kGroup, 0x82}, "*"}, {{kShared, 0x82}, "c2o-never-made"}, {{kShared, 0x81}, "a2o-tub-shared"}, {{kGlobals, 0x81}, "a-global"}, {{kGlobals, 0x82}, "c-global"},
        {{kGroup, 0x83}, "soc-hug-hugger"}};
    auto names = [&](uint32_t group, uint16_t table, uint16_t i) {
        auto it = lists.find({group, table});
        return i == 0 && it != lists.end() ? it->second : std::string{};
    };
    const std::set<std::string> exist{"a2c-soc-hug-hugger", "c2c-soc-hug-hugger", "t2o-tub-own", "c-global"};
    vm.animation_exists = [&](const std::string& n) { return exist.contains(n); };
    auto played = [&](int16_t age) {
        me.person_data[58] = age;
        std::vector<std::string> out;
        for (const auto& step : vm.plan(0x1000, me, other, 2, names).steps) out.push_back(step.sim_animation);
        return out;
    };
    using Names = std::vector<std::string>;
    CHECK(played(19) == (Names{"a2o-tub-own", "a2o-tub-shared", "a-global", "a2c-soc-hug-hugger"}));
    // A teen has its own of one, and does as an adult otherwise.
    CHECK(played(16) == (Names{"t2o-tub-own", "a2o-tub-shared", "a-global", "a2c-soc-hug-hugger"}));
    // (A mark in the child's list is no animation: the adults'.)
    CHECK(played(3) == (Names{"a2o-tub-own", "a2o-tub-shared", "c-global", "c2c-soc-hug-hugger"}));
}

TEST_CASE("scripts see what two Sims are to each other in the neighborhood")
{
    // The lasting feeling (2) between the stack object and me into temp 0,
    // if they know each other; then the daily one (0) is set to 120.
    const std::vector<uint8_t> read{2, 1, 10, 0, 0, 3, 11, 0, 8, 0, 0, 0, 0, 0, 0, 0};
    const std::vector<uint8_t> write{0, 4, 10, 0, 0, 3, 11, 0, 7, 120, 0, 0, 0, 0, 0, 0};
    const auto code = script("Friends?", 0x8007, 0, 0, {{0x001A, 1, F, read}, {0x001A, T, F, write}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, friend_;
    me.id = 1;
    me.data.assign(16, 0);
    me.data[11] = 1;
    friend_.id = 2;
    friend_.private_group = kGroup;
    me.person = friend_.person = true;
    me.person_data.assign(80, 0);
    friend_.person_data.assign(80, 0);
    me.person_data[31] = 7;
    friend_.person_data[31] = 9;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &friend_}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    std::optional<int16_t> lasting;
    std::vector<int> set;
    vm.neighbor_relationship = [&](int16_t from, int16_t to, int) -> std::optional<int16_t> {
        CHECK(from == 9 && to == 7);
        return lasting;
    };
    vm.set_neighbor_relationship = [&](int16_t from, int16_t to, int var, int16_t value) { set = {from, to, var, value}; };
    CHECK(!vm.start(0x1000, me, friend_, 2).result); // strangers
    CHECK(set.empty());
    lasting = 62;
    CHECK(vm.start(0x1000, me, friend_, 2).result);
    CHECK(me.temps[0] == 62);
    CHECK((set == std::vector<int>{9, 7, 0, 100}));
}

TEST_CASE("Change Light takes its level and time from the script or from temps")
{
    const auto code = script("Off, On", 0x8007, 0, 0,
        {{0x006F, 1, F, {0, 0, 10, 0, 0, 30, 0, 0}}, {0x006F, T, F, {0, 3, 10, 0, 0, 30, 0, 0}}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject lamp;
    lamp.id = 4;
    lamp.private_group = kGroup;
    SimAntics vm(library, [&](int16_t id) -> VmObject* { return id == 4 ? &lamp : nullptr; });
    std::vector<int> seen;
    vm.change_light = [&](int16_t object, int level, int ticks) { seen.insert(seen.end(), {object, level, ticks}); };
    lamp.temps[0] = 80;
    lamp.temps[1] = 5;
    CHECK(vm.start(0x1000, lamp, lamp, 4).done);
    CHECK((seen == std::vector<int>{4, 0, 30, 4, 80, 5}));
}

TEST_CASE("an interaction that runs at once is offered, and marked")
{
    std::vector<InteractionEntry> entries(2);
    entries[0].action = 0x1000;
    entries[0].flags = 0x0C00 | InteractionEntry::kRunImmediately;
    entries[1].action = 0x1001;
    entries[1].flags = 0x0C00;
    entries[1].name_index = 1;
    StringTable names;
    for (const char* n : {"Turn On", "Dust"}) names.entries.push_back({1, n, {}});
    const auto menu = menu_entries(entries, names, 'a');
    CHECK(menu.size() == 2);
    CHECK(menu[0].immediate && !menu[1].immediate);
}

TEST_CASE("an interaction a script starts is given what its own was, or temps 4 to 7")
{
    // Interaction 2 of the object in local 0, onto the stack object.
    const auto passing = [](uint8_t how) { return std::vector<uint8_t>{2, 0, 3, 2, 0, 10, 0, 0, 10, 0, 0, 10, 0, 0, how, 0}; };
    const auto code = script("Have A...", 0x8007, 2, 1, {{0x000D, 1, F, passing(1)}, {0x000D, 2, F, passing(4)}, {0x000D, T, F, passing(0)}});
    std::string error;
    auto pkg = DbpfPackage::from_memory(package_of({{ResourceKey{type_ids::Behavior, kGroup, 0x1000, 0}, code}}), error);
    CHECK(pkg.has_value());
    ResourceIndex index;
    index.add_package(std::move(*pkg));
    BehaviorLibrary library(index);
    VmObject me, fridge;
    me.id = 1;
    me.person = true;
    me.temps[4] = 40;
    me.temps[5] = 50;
    fridge.id = 2;
    fridge.private_group = kGroup;
    std::map<int16_t, VmObject*> objects{{1, &me}, {2, &fridge}};
    SimAntics vm(library, [&](int16_t id) -> VmObject* {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second;
    });
    std::vector<std::vector<int16_t>> given;
    vm.push_interaction = [&](int16_t, int16_t, int row, bool, const std::vector<int16_t>& args) {
        CHECK(row == 2);
        given.push_back(args);
        return true;
    };
    CHECK(vm.start(0x1000, me, fridge, 2, std::vector<int16_t>{7, 11}).result);
    CHECK(given.size() == 3);
    if (given.size() == 3) {
        CHECK(given[0].size() >= 2 && given[0][0] == 7 && given[0][1] == 11);
        CHECK((given[1] == std::vector<int16_t>{40, 50, 0, 0}));
        CHECK(given[2].empty());
    }
}
