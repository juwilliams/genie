#include "content/sim_animation.h"

#include "content/binary_reader.h"
#include "content/hash.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace genie {

namespace {

constexpr uint32_t kRcolMark = 0xFFFF0001;

bool same_name(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

// String sections are padded so that their length (from where they start)
// rounds up: the game writes `length % 4` filler bytes.
void skip_padding(BinaryReader& r, size_t start)
{
    r.skip((r.pos() - start) % 4);
}

// A component's keys. `packed` holds the curve kind (low 2 bits: 0 one value
// per evenly spaced frame, the first at the start and the last at the end;
// 1 and 2 timed keys with one or two tangents), the
// fixed-point kind (bits 2-4) and a float flag (bit 4 set: 32-bit floats).
bool read_keys(BinaryReader& r, int count, uint8_t packed, int duration, std::vector<AnimationChannel::Key>& out, std::string& error)
{
    const int curve = packed & 3;
    const bool is_float = (packed & 0x10) != 0;
    int bits = 0;
    float divisor = 1;
    if (!is_float) {
        const int kind = (packed >> 2) & 7;
        const bool timed = curve != 0;
        switch (kind) {
        case 0: bits = timed ? 16 : 15; divisor = 128; break;
        case 1: bits = timed ? 16 : 15; divisor = timed ? 2048.0f : 1024.0f; break;
        case 3: bits = timed ? 16 : 15; divisor = timed ? 8192.0f : 4096.0f; break;
        default:
            error = std::format("unknown animation key format {:#x}", packed);
            return false;
        }
    }
    // A signed fixed-point number whose sign is bit `bits`.
    auto fixed = [&](int32_t v) {
        v &= (1 << (bits + 1)) - 1;
        if (v & (1 << bits)) v -= 1 << (bits + 1);
        return static_cast<float>(v) / divisor;
    };
    // A value; a 16-bit fixed value borrows the top bit of the time before it.
    auto value = [&](uint16_t* time) {
        if (is_float) return r.f32();
        if (bits == 16 && time) {
            const int32_t v = (static_cast<int16_t>(r.u16()) * 2) | ((*time >> 15) & 1);
            *time &= 0x7FFF;
            return fixed(v);
        }
        return fixed(r.u16());
    };
    out.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count && r.ok(); ++i) {
        if (curve == 0) {
            // (Spaced count - 1 apart, so the last is at the end: timed at
            // count apart, a baked arm lagged its own hand targets.)
            const float spacing = static_cast<float>(count > 1 ? count - 1 : 1);
            out.push_back({static_cast<float>(duration) * static_cast<float>(i) / spacing, value(nullptr)});
            continue;
        }
        uint16_t time = r.u16();
        const float v = value(&time);
        r.u16(); // tangent
        if (curve == 2) r.u16();
        out.push_back({static_cast<float>(time), v});
    }
    return r.ok();
}

} // namespace

float AnimationChannel::sample(size_t component, float tick) const
{
    if (component >= components.size() || components[component].empty()) return 0;
    const auto& keys = components[component];
    if (tick <= keys.front().tick) return keys.front().value;
    for (size_t i = 1; i < keys.size(); ++i) {
        if (tick <= keys[i].tick) {
            const Key& a = keys[i - 1];
            const Key& b = keys[i];
            const float span = b.tick - a.tick;
            float to = b.value;
            if (kind == EulerDegrees) {
                // An angle turns the short way between its keys: keyed
                // -147 then 169 is a 44 degree turn through 180, not 316
                // degrees back through 0 (which swung wrists and elbows
                // right round between keys).
                while (to - a.value > 180.0f) to -= 360.0f;
                while (to - a.value < -180.0f) to += 360.0f;
            }
            return span < 1e-6f ? to : a.value + (to - a.value) * (tick - a.tick) / span;
        }
    }
    return keys.back().value;
}

float Animation::walk_speed() const
{
    float total = 0;
    int feet = 0;
    for (const char* foot : {"l_foot_ikctr", "r_foot_ikctr"}) {
        const AnimationChannel* c = find(foot, AnimationChannel::Position);
        if (!c || duration_ticks <= 0) continue;
        constexpr int kSamples = 48;
        float y[kSamples], z[kSamples], lowest = 1e9f;
        for (int i = 0; i < kSamples; ++i) {
            const float tick = static_cast<float>(duration_ticks) * i / kSamples;
            y[i] = c->sample(1, tick);
            z[i] = c->sample(2, tick);
            lowest = std::min(lowest, z[i]);
        }
        // While the foot is down it slides back at the walking speed.
        float slide = 0;
        int steps = 0;
        for (int i = 0; i < kSamples; ++i) {
            const int j = (i + 1) % kSamples;
            if (z[i] > lowest + 0.02f || z[j] > lowest + 0.02f || y[j] >= y[i]) continue;
            slide += y[i] - y[j];
            ++steps;
        }
        if (steps == 0) continue;
        total += slide / (steps * seconds() / kSamples);
        ++feet;
    }
    return feet > 0 ? total / feet : 0.0f;
}

bool Animation::sim_body(std::string_view target)
{
    return same_name(target, "auskel") || same_name(target, "cuskel") || same_name(target, "puskel") || same_name(target, "buskel");
}

bool Animation::sim_target(int target) const
{
    if (target < 0 || static_cast<size_t>(target) >= targets.size()) return false;
    std::string t = targets[static_cast<size_t>(target)];
    for (char& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return sim_body(t) || t == "*" || t.ends_with("blends");
}

bool Animation::moves_sim_root() const
{
    return find("root_rot", AnimationChannel::Rotation, 3, Skeletons::Sim) || find("root_trans", AnimationChannel::Position, 3, Skeletons::Sim);
}

Animation Animation::over(const Animation& base, float base_tick) const
{
    Animation out = *this;
    // The Sim's body target in this animation, for the channels it gains.
    int body = 0;
    for (size_t t = 0; t < targets.size(); ++t) {
        if (sim_body(targets[t])) body = static_cast<int>(t);
    }
    for (const AnimationChannel& c : base.channels) {
        if (!base.sim_target(c.target) || !sim_body(base.targets[static_cast<size_t>(c.target)])) continue;
        const bool moved = std::any_of(channels.begin(), channels.end(), [&](const AnimationChannel& mine) {
            return mine.attribute == c.attribute && same_name(mine.name, c.name) && sim_target(mine.target);
        });
        if (moved) continue;
        AnimationChannel held = c;
        held.target = body;
        for (size_t k = 0; k < held.components.size(); ++k) held.components[k] = {{0.0f, c.sample(k, base_tick)}};
        out.channels.push_back(std::move(held));
    }
    // And the IK chains of the limbs it leaves to the base (a foot planted
    // by the base's chain stays planted under a sip).
    for (const IkChain& chain : base.ik_chains) {
        if (!base.sim_target(chain.target)) continue;
        if (std::any_of(ik_chains.begin(), ik_chains.end(), [&](const IkChain& mine) { return mine.end == chain.end && sim_target(mine.target); })) continue;
        // Nor a limb it turns itself, joint by joint: a spoon lifted to the
        // mouth kept the hand where sitting down had put it.
        if (std::any_of(channels.begin(), channels.end(), [&](const AnimationChannel& c) {
                return c.attribute == AnimationChannel::Rotation && sim_target(c.target) && crc32_mpeg2(c.name) == chain.begin;
            }))
            continue;
        IkChain added = chain;
        added.target = body;
        out.ik_chains.push_back(std::move(added));
    }
    return out;
}

Animation Animation::held_at(float tick) const
{
    Animation out;
    out.targets = targets;
    out.ik_chains = ik_chains;
    out.duration_ticks = duration_ticks;
    out.channels.reserve(channels.size());
    for (const AnimationChannel& c : channels) {
        AnimationChannel held;
        held.name = c.name;
        held.target = c.target;
        held.attribute = c.attribute;
        held.kind = c.kind;
        held.components.resize(c.components.size());
        for (size_t k = 0; k < c.components.size(); ++k) held.components[k] = {{0.0f, c.sample(k, tick)}};
        out.channels.push_back(std::move(held));
    }
    return out;
}

Animation Animation::with(const Animation& overlay, bool replace) const
{
    Animation out = *this;
    int body = 0;
    for (size_t t = 0; t < targets.size(); ++t) {
        if (sim_body(targets[t])) body = static_cast<int>(t);
    }
    for (const AnimationChannel& c : overlay.channels) {
        if (!overlay.sim_target(c.target) || !sim_body(overlay.targets[static_cast<size_t>(c.target)])) continue;
        auto mine = std::find_if(out.channels.begin(), out.channels.end(), [&](const AnimationChannel& m) {
            return m.attribute == c.attribute && same_name(m.name, c.name) && out.sim_target(m.target);
        });
        if (mine != out.channels.end() && !replace) continue;
        AnimationChannel added = c;
        added.target = body;
        if (mine != out.channels.end()) *mine = std::move(added);
        else out.channels.push_back(std::move(added));
    }
    // A limb the overlay turns itself, with no target for it, isn't held
    // where the base has it any more: a child's dance has none for its hands,
    // and a stance with its hands on its hips kept them there.
    if (replace && overlay.moves_sim_root()) {
        std::erase_if(out.ik_chains, [&](const IkChain& m) {
            if (!out.sim_target(m.target)) return false;
            if (std::any_of(overlay.ik_chains.begin(), overlay.ik_chains.end(), [&](const IkChain& c) { return c.end == m.end && overlay.sim_target(c.target); })) return false;
            return std::any_of(overlay.channels.begin(), overlay.channels.end(), [&](const AnimationChannel& c) {
                return c.attribute == AnimationChannel::Rotation && overlay.sim_target(c.target) && crc32_mpeg2(c.name) == m.begin;
            });
        });
    }
    // A carry pose holds the arm by its hand target (the espresso cup's
    // keeps the hand up by the collarbone): its IK chains come along, in
    // place of the base's for the same limb. (Taking its channels alone
    // left the walk's own arm swing in charge.)
    for (const IkChain& chain : overlay.ik_chains) {
        if (!overlay.sim_target(chain.target)) continue;
        IkChain added = chain;
        added.target = body;
        auto mine = std::find_if(out.ik_chains.begin(), out.ik_chains.end(), [&](const IkChain& m) { return m.end == chain.end && out.sim_target(m.target); });
        if (mine != out.ik_chains.end() && !replace) continue;
        // Nor over an arm the base animation moves itself.
        if (!replace && std::any_of(channels.begin(), channels.end(), [&](const AnimationChannel& c) {
                const uint32_t h = crc32_mpeg2(c.name);
                return c.attribute == AnimationChannel::Rotation && sim_target(c.target) && (h == chain.end || h == chain.begin);
            }))
            continue;
        if (mine != out.ik_chains.end()) *mine = std::move(added);
        else out.ik_chains.push_back(std::move(added));
    }
    return out;
}

Animation Animation::topped_by(const Animation& over) const
{
    Animation out = *this;
    for (const AnimationChannel& c : over.channels) {
        // Its skeleton by name, this one's numbering.
        const std::string& skeleton = c.target >= 0 && static_cast<size_t>(c.target) < over.targets.size() ? over.targets[static_cast<size_t>(c.target)] : std::string();
        int target = out.target_named(skeleton);
        if (target < 0) {
            target = static_cast<int>(out.targets.size());
            out.targets.push_back(skeleton);
        }
        AnimationChannel added = c;
        added.target = target;
        auto mine = std::find_if(out.channels.begin(), out.channels.end(), [&](const AnimationChannel& m) {
            return m.attribute == c.attribute && m.target == target && same_name(m.name, c.name);
        });
        if (mine != out.channels.end()) *mine = std::move(added);
        else out.channels.push_back(std::move(added));
    }
    return out;
}

bool Animation::only_shapes() const
{
    return !channels.empty() && std::all_of(channels.begin(), channels.end(), [](const AnimationChannel& c) { return c.attribute == AnimationChannel::Weight; });
}

int Animation::target_named(std::string_view skeleton) const
{
    for (size_t t = 0; t < targets.size(); ++t) {
        if (same_name(targets[t], skeleton)) return static_cast<int>(t);
    }
    return -1;
}

const AnimationChannel* Animation::find(std::string_view node, int attribute, size_t component_count, Skeletons which, int target) const
{
    for (const AnimationChannel& c : channels) {
        if (c.attribute != attribute || c.components.size() < component_count || !same_name(c.name, node)) continue;
        if (target >= 0 && c.target != target) continue;
        if (which != Skeletons::Any && sim_target(c.target) != (which == Skeletons::Sim)) continue;
        return &c;
    }
    return nullptr;
}

std::optional<Animation> Animation::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    uint32_t first = r.u32();
    bool long_links = false;
    if (first == kRcolMark) {
        long_links = true;
        first = r.u32();
    }
    r.skip(static_cast<size_t>(first) * (long_links ? 16 : 12));
    const uint32_t blocks = r.u32();
    if (!r.ok() || blocks == 0 || blocks > 64) {
        error = "animation has no blocks";
        return std::nullopt;
    }
    const uint32_t block_type = r.u32();
    r.skip((blocks - 1) * 4);
    // Block type info, then its cSGResource (type info + name).
    r.var_string();
    const uint32_t id = r.u32();
    const uint32_t version = r.u32();
    if (!r.ok() || id != block_type || id != type_ids::Animation) {
        error = "not an animation";
        return std::nullopt;
    }
    if (version <= 5) {
        error = std::format("animation version {} is not supported", version);
        return std::nullopt;
    }
    Animation a;
    r.var_string();
    r.u32();
    r.u32();
    a.name = r.var_string();

    r.u32(); // serialized size
    a.duration_ticks = r.u16();
    const int targets = r.u16();
    r.u16(); // events
    r.skip(2); // data string length, version
    a.flags = r.u8();
    a.priority = r.u8();
    a.locomotion_type = r.u8();
    r.skip(1 + 16); // skeleton tag length; reserved
    a.heading_offset = r.f32();
    a.locomotion_distance = r.f32();
    r.skip(3 * 4); // cycle portion done, stride length, stride velocity
    a.velocity = r.f32();
    a.turn_rotation = r.f32();
    r.skip(2 * 4); // pre-stretch factor, root stretch displacement
    size_t start = r.pos();
    r.c_string(); // skeleton tag
    r.c_string(); // data string
    skip_padding(r, start);

    std::vector<int> channel_counts(static_cast<size_t>(targets)), chain_counts(static_cast<size_t>(targets));
    for (int i = 0; i < targets && r.ok(); ++i) {
        r.skip(8);
        r.u16(); // animation type
        channel_counts[static_cast<size_t>(i)] = r.u16();
        chain_counts[static_cast<size_t>(i)] = r.u8();
        r.skip(1 + 2 + 12); // channel type, tag length, reserved
    }
    start = r.pos();
    for (int i = 0; i < targets && r.ok(); ++i) a.targets.push_back(r.c_string());
    skip_padding(r, start);

    std::vector<uint32_t> flags;
    std::vector<int> owners;
    for (int i = 0; i < targets && r.ok(); ++i) {
        for (int j = 0; j < channel_counts[static_cast<size_t>(i)] && r.ok(); ++j) {
            r.skip(8);
            r.u32(); // name hash
            r.u32();
            flags.push_back(r.u32());
            owners.push_back(i);
            r.u32();
        }
    }
    if (!r.ok() || flags.size() > 4096) {
        error = "animation channel table is truncated";
        return std::nullopt;
    }
    a.channels.resize(flags.size());
    for (size_t c = 0; c < a.channels.size(); ++c) a.channels[c].target = owners[c];
    start = r.pos();
    for (auto& c : a.channels) c.name = r.c_string();
    skip_padding(r, start);

    struct Component {
        int keys;
        uint8_t packed;
    };
    std::vector<std::vector<Component>> components(flags.size());
    for (size_t c = 0; c < flags.size() && r.ok(); ++c) {
        const uint32_t count = flags[c] >> 29;
        for (uint32_t k = 0; k < count; ++k) {
            const int keys = r.u16();
            const uint8_t packed = r.u8();
            r.skip(5);
            components[c].push_back({keys, packed});
        }
        a.channels[c].attribute = static_cast<int>((flags[c] >> 17) & 0x1F);
        a.channels[c].kind = static_cast<int>((flags[c] >> 22) & 7);
    }
    for (size_t c = 0; c < flags.size() && r.ok(); ++c) {
        const int duration = static_cast<int>(flags[c] & 0x7FFF);
        for (const Component& comp : components[c]) {
            auto& keys = a.channels[c].components.emplace_back();
            if (!read_keys(r, comp.keys, comp.packed, duration, keys, error)) {
                if (error.empty()) error = "animation keys are truncated";
                return std::nullopt;
            }
        }
    }
    if (!r.ok()) {
        error = "animation is truncated";
        return std::nullopt;
    }
    a.events = parse_animation_events(data);
    // The IK chains follow the keys (as OpenTS2 reads them): each target's
    // chains, then each chain's targets. Every name hash is followed by a
    // zero byte.
    {
        BinaryReader ik = r;
        auto hash = [&] {
            const uint32_t h = ik.u32();
            ik.u8();
            return h;
        };
        for (int t = 0; t < targets && ik.ok(); ++t) {
            for (int c = 0; c < chain_counts[static_cast<size_t>(t)] && ik.ok(); ++c) {
                Animation::IkChain chain;
                ik.skip(8);
                chain.target = ik.u16();
                chain.targets.resize(std::min<size_t>(ik.u16(), 16));
                chain.name = hash();
                chain.name_mirror = hash();
                chain.strategy = ik.u32();
                chain.begin = hash();
                chain.begin_mirror = hash();
                chain.end = hash();
                chain.end_mirror = hash();
                chain.twist = hash();
                chain.twist_bone = hash();
                chain.twist_bone_mirror = hash();
                chain.weight = hash();
                ik.u32();
                chain.target = t;
                a.ik_chains.push_back(std::move(chain));
            }
        }
        for (Animation::IkChain& chain : a.ik_chains) {
            for (Animation::IkTarget& g : chain.targets) {
                ik.skip(8 + 2 + 2);
                g.type = ik.u8();
                g.bone = hash();
                g.bone_mirror = hash();
                g.rotation = hash();
                g.rotation2 = hash();
                g.translation = hash();
                g.contact = hash();
            }
        }
        if (!ik.ok()) a.ik_chains.clear();
    }
    // The IK chains follow the keys. Each hand target in them reads: a
    // byte (1 when it is keyed from a joint), that joint's hash twice (the
    // second for the mirrored animation), then the target, its turn, the
    // target again and its weight, each hash followed by a zero.
    {
        std::vector<std::pair<uint32_t, const std::string*>> hands;
        for (const AnimationChannel& c : a.channels) {
            if (c.name.find("control") == std::string::npos || c.name.ends_with("rot") || c.name.ends_with("_a")) continue;
            const uint32_t h = crc32_mpeg2(c.name);
            if (std::none_of(hands.begin(), hands.end(), [&](const auto& x) { return x.first == h; })) hands.push_back({h, &c.name});
        }
        auto u32 = [&](size_t at) {
            return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 | static_cast<uint32_t>(data[at + 2]) << 16 |
                   static_cast<uint32_t>(data[at + 3]) << 24;
        };
        for (size_t p = r.pos(); !hands.empty() && p + 30 <= data.size(); ++p) {
            if (data[p] > 1 || data[p + 5] || data[p + 10] || data[p + 15] || data[p + 20] || data[p + 25]) continue;
            const uint32_t goal = u32(p + 11);
            if (goal != u32(p + 21)) continue;
            auto it = std::find_if(hands.begin(), hands.end(), [&](const auto& x) { return x.first == goal; });
            if (it == hands.end()) continue;
            const uint32_t joint = data[p] ? u32(p + 1) : 0;
            if (joint) a.target_frames.push_back({*it->second, joint});
            hands.erase(it);
            p += 29;
        }
    }
    return a;
}

uint32_t Animation::target_frame(std::string_view target) const
{
    for (const auto& [name, joint] : target_frames) {
        if (name.size() == target.size() && std::equal(name.begin(), name.end(), target.begin(), [](char x, char y) {
                return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
            }))
            return joint;
    }
    return 0;
}

std::string AnimationEvent::value(std::string_view key) const
{
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string_view line(text.data() + at, end - at);
        if (line.size() > key.size() && line.substr(0, key.size()) == key && line[key.size()] == '=') {
            std::string v(line.substr(key.size() + 1));
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
        at = end + 1;
    }
    return {};
}

std::vector<AnimationEvent> parse_animation_events(std::span<const uint8_t> data)
{
    auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | data[at + 1] << 8); };
    auto u32 = [&](size_t at) {
        return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 | static_cast<uint32_t>(data[at + 2]) << 16 |
               static_cast<uint32_t>(data[at + 3]) << 24;
    };
    constexpr size_t kRecord = 14;
    auto record_at = [&](size_t at) {
        if (at + kRecord > data.size()) return false;
        const uint16_t type = u16(at + 6), length = u16(at + 8);
        // 8: an effect started or stopped (effectName, boneName, op).
        return u32(at) == u32(at + 10) && (type == 8 || (type >= 1000 && type < 1100)) && length > 0 && length < 4096;
    };
    // The longest run of back-to-back records is the event table.
    size_t best_start = 0, best_count = 0;
    for (size_t i = 0; i + kRecord <= data.size(); ++i) {
        if (!record_at(i)) continue;
        size_t n = 0;
        while (record_at(i + n * kRecord)) ++n;
        if (n > best_count) {
            best_count = n;
            best_start = i;
        }
        i += n * kRecord - 1;
    }
    std::vector<AnimationEvent> out;
    size_t text = best_start + best_count * kRecord;
    for (size_t k = 0; k < best_count; ++k) {
        const size_t at = best_start + k * kRecord;
        const uint16_t length = u16(at + 8);
        if (text + length > data.size()) break;
        AnimationEvent e;
        e.tick = static_cast<float>(u16(at + 4));
        e.type = u16(at + 6);
        e.text.assign(reinterpret_cast<const char*>(data.data() + text), length);
        out.push_back(std::move(e));
        text += length + 1; // each text ends in a zero
    }
    // Settings text, or not an event table after all.
    std::erase_if(out, [](const AnimationEvent& e) { return e.text.find('=') == std::string::npos; });
    return out;
}

} // namespace genie
