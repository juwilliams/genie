#include "content/sim_animation.h"

#include "content/binary_reader.h"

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
// per evenly spaced frame, 1 and 2 timed keys with one or two tangents), the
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
            out.push_back({static_cast<float>(duration) * static_cast<float>(i) / static_cast<float>(count), value(nullptr)});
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
            return span < 1e-6f ? b.value : a.value + (b.value - a.value) * (tick - a.tick) / span;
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

const AnimationChannel* Animation::find(std::string_view node, int attribute, size_t component_count) const
{
    for (const AnimationChannel& c : channels) {
        if (c.attribute == attribute && c.components.size() >= component_count && same_name(c.name, node)) return &c;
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
    r.skip(2 + 4 + 16 + 9 * 4); // string length and version; flags, priority, locomotion, tag length; reserved; locomotion values
    size_t start = r.pos();
    r.c_string(); // skeleton tag
    r.c_string(); // data string
    skip_padding(r, start);

    std::vector<int> channel_counts(static_cast<size_t>(targets));
    for (int i = 0; i < targets && r.ok(); ++i) {
        r.skip(8);
        r.u16(); // animation type
        channel_counts[static_cast<size_t>(i)] = r.u16();
        r.skip(1 + 1 + 2 + 12); // IK chains, channel type, tag length, reserved
    }
    start = r.pos();
    for (int i = 0; i < targets && r.ok(); ++i) r.c_string();
    skip_padding(r, start);

    std::vector<uint32_t> flags;
    for (int i = 0; i < targets && r.ok(); ++i) {
        for (int j = 0; j < channel_counts[static_cast<size_t>(i)] && r.ok(); ++j) {
            r.skip(8);
            r.u32(); // name hash
            r.u32();
            flags.push_back(r.u32());
            r.u32();
        }
    }
    if (!r.ok() || flags.size() > 4096) {
        error = "animation channel table is truncated";
        return std::nullopt;
    }
    a.channels.resize(flags.size());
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
    return a;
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
        return u32(at) == u32(at + 10) && type >= 1000 && type < 1100 && length > 0 && length < 4096;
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
