#include "content/ambience.h"

#include "content/hash.h"
#include "content/property_set.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>

namespace genie {
namespace {

std::string_view trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::vector<std::string> split_list(std::string_view s)
{
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string_view::npos) end = s.size();
        const auto item = trim(s.substr(start, end - start));
        if (!item.empty()) out.push_back(lower(item));
        start = end + 1;
    }
    return out;
}

std::optional<float> to_float(std::string_view s)
{
    s = trim(s);
    if (s.empty()) return std::nullopt;
    // strtof accepts ".5", which from_chars does too, but keep one path for MSVC and GCC alike.
    std::string tmp(s);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end == tmp.c_str()) return std::nullopt;
    while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (*end) return std::nullopt;
    return v;
}

int to_int(std::string_view s)
{
    int v = 0;
    s = trim(s);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

// Splits a list of names into terms: a name the layer has a curve for goes
// with the term before it.
std::vector<AmbienceLayer::Term> terms(std::string_view list, const std::unordered_map<std::string, AmbienceCurve>& curves)
{
    std::vector<AmbienceLayer::Term> out;
    for (const std::string& name : split_list(list)) {
        if (curves.contains(name) && !out.empty() && out.back().curve.empty()) out.back().curve = name;
        else out.push_back({name, {}});
    }
    return out;
}

} // namespace

float AmbienceCurve::operator()(float x) const
{
    if (points.empty()) return 1.0f;
    if (x <= points.front().first) return points.front().second;
    for (size_t i = 1; i < points.size(); ++i) {
        const auto [x1, y1] = points[i];
        if (x <= x1) {
            const auto [x0, y0] = points[i - 1];
            if (x1 <= x0) return y1;
            return y0 + (y1 - y0) * (x - x0) / (x1 - x0);
        }
    }
    return points.back().second;
}

AmbienceCurve AmbienceCurve::parse(std::string_view text)
{
    AmbienceCurve c;
    std::vector<float> v;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(',', start);
        if (end == std::string_view::npos) end = text.size();
        const auto f = to_float(text.substr(start, end - start));
        if (!f) return {};
        v.push_back(*f);
        start = end + 1;
    }
    if (v.size() < 2 || v.size() % 2 != 0) return {};
    for (size_t i = 0; i + 1 < v.size(); i += 2) c.points.emplace_back(v[i], v[i + 1]);
    return c;
}

const AmbienceScore::Cell* AmbienceScore::cell(int column, int row) const
{
    if (column < 0 || row < 0 || column >= columns || row >= rows) return nullptr;
    const size_t i = static_cast<size_t>(row) * static_cast<size_t>(columns) + static_cast<size_t>(column);
    return i < cells.size() ? &cells[i] : nullptr;
}

std::optional<AmbienceScore> AmbienceScore::parse(std::span<const uint8_t> data, std::string& error)
{
    const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
    if (!text.starts_with("version")) {
        error = "not a score";
        return std::nullopt;
    }
    std::vector<std::vector<std::string>> rows;
    size_t pos = 0;
    bool first = true;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (first) { // "version 7"
            first = false;
            continue;
        }
        if (trim(line).empty() || trim(line).front() == '#') continue;
        std::vector<std::string> fields;
        size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
            size_t j = i;
            while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j]))) ++j;
            if (j > i) {
                std::string f(line.substr(i, j - i));
                std::erase(f, '"');
                if (!f.empty()) fields.push_back(std::move(f));
            }
            i = j;
        }
        if (!fields.empty()) rows.push_back(std::move(fields));
    }
    if (rows.empty() || rows.front().size() < 14) {
        error = "score has no header";
        return std::nullopt;
    }
    AmbienceScore s;
    const auto& h = rows.front();
    s.volume = std::clamp(to_int(h[0]) / 1024.0f, 0.0f, 1.0f);
    s.min_playing = std::max(0, to_int(h[2]));
    s.max_playing = std::max(s.min_playing, to_int(h[3]));
    s.rows = std::max(0, to_int(h[4]));
    s.columns = std::max(0, to_int(h[5]));
    s.tempo = static_cast<float>(std::max(1, to_int(h[6])));
    s.beats_per_bar = std::max(1, to_int(h[7]));
    s.window_columns = std::clamp(to_int(h[8]), 1, std::max(1, s.columns));
    s.window_rows = std::clamp(to_int(h[9]), 1, std::max(1, s.rows));
    s.step_columns = std::max(0, to_int(h[10]));
    s.step_rows = std::max(0, to_int(h[11]));
    if (s.rows <= 0 || s.columns <= 0) {
        error = "score has no grid";
        return std::nullopt;
    }
    for (size_t r = 1; r < rows.size(); ++r) {
        const auto& f = rows[r];
        Cell c;
        if (f.size() >= 19 && lower(f[18]) != "none") {
            c.volume = std::clamp(to_int(f[0]) / 1024.0f, 0.0f, 1.0f);
            c.random_volume = to_int(f[1]) != 0;
            c.pan = std::clamp((to_int(f[2]) - 512) / 512.0f, -1.0f, 1.0f);
            c.random_pan = to_int(f[4]) != 0;
            c.delay_beats = static_cast<float>(to_int(f[7]));
            c.random_delay = to_int(f[8]) != 0;
            c.probability = std::clamp(to_int(f[12]), 0, 100);
            c.pitch_low = to_int(f[13]);
            c.pitch_high = std::max(c.pitch_low, to_int(f[14]));
            std::string clip = f[18];
            if (const auto dot = clip.rfind('.'); dot != std::string::npos) clip.resize(dot);
            c.clip = std::move(clip);
            for (size_t k = 19; k < f.size(); ++k) {
                const std::string& e = f[k];
                const auto comma = e.find(',');
                if (e.size() < 5 || e.front() != '(' || comma == std::string::npos) continue;
                c.exclusions.emplace_back(to_int(std::string_view(e).substr(1, comma - 1)),
                    to_int(std::string_view(e).substr(comma + 1, e.size() - comma - 2)));
            }
        }
        s.cells.push_back(std::move(c));
    }
    s.cells.resize(static_cast<size_t>(s.rows) * static_cast<size_t>(s.columns));
    return s;
}

std::optional<AmbienceLayer> AmbienceLayer::parse(std::string id, std::span<const uint8_t> data, std::string& error)
{
    auto set = PropertySet::parse(data, error);
    if (!set) return std::nullopt;
    const std::string* name = set->get("Name");
    if (!name) {
        error = "not an ambience layer";
        return std::nullopt;
    }
    AmbienceLayer l;
    l.id = std::move(id);
    l.name = *name;
    // Every value that reads as a curve may be named by the lists below.
    for (const auto& [key, value] : set->values()) {
        if (value.find(',') == std::string::npos) continue;
        auto c = AmbienceCurve::parse(value);
        if (!c.empty()) l.curves[lower(key)] = std::move(c);
    }
    auto str = [&](std::string_view key) -> std::string_view {
        const std::string* v = set->get(key);
        return v ? std::string_view(*v) : std::string_view();
    };
    auto num = [&](std::string_view key, float fallback) {
        const auto v = to_float(str(key));
        return v ? *v : fallback;
    };
    l.enabled = terms(str("EnabledPrimitiveIds"), l.curves);
    l.and_partitions = split_list(str("ANDPartitionPrimitiveIds"));
    l.not_partitions = split_list(str("NOTPartitionPrimitiveIds"));
    if (auto g = set->get_u32("FreshnessGroupId")) l.score_group = *g;
    l.score_name = std::string(trim(str("FreshnessScoreName")));
    l.score_volume = terms(str("FreshnessVolumePrimitives"), l.curves);
    l.score_min_distance = num("FreshnessMinDistance", 0);
    l.score_2d = lower(trim(str("FreshnessSpatialMode"))) == "2d";
    l.loop_name = std::string(trim(str("AmbientLoopName")));
    l.loop_volume = terms(str("LoopVolumePrimitives"), l.curves);
    l.loop_lerp_steps = std::max(1.0f, num("LoopVolumeLerpSteps", 30));
    l.loop_2d = lower(trim(str("LoopSpatialMode"))) == "2d";
    return l;
}

AmbienceConfig AmbienceConfig::load(const ResourceIndex& resources, std::string& warnings)
{
    AmbienceConfig config;
    const auto keys = resources.keys_of_type(type_ids::SoundSettings);
    std::unordered_map<uint32_t, ResourceKey> by_high;
    std::optional<PropertySet> list;
    for (const ResourceKey& k : keys) {
        by_high.emplace(k.instance_high, k);
        if (list) continue;
        std::string error;
        auto data = resources.read(k, error);
        if (!data) continue;
        const std::string_view text(reinterpret_cast<const char*>(data->data()), data->size());
        if (text.find("\"LayerIds\"") == std::string_view::npos) continue;
        list = PropertySet::parse(*data, error);
    }
    if (!list) {
        warnings = "no ambience layer list";
        return config;
    }
    auto curve = [&](std::string_view key, AmbienceCurve& out) {
        if (const std::string* v = list->get(key)) {
            auto c = AmbienceCurve::parse(*v);
            if (!c.empty()) out = std::move(c);
        }
    };
    curve("NHAmbienceZoomRadiusCurve", config.hood_radius);
    curve("LotAmbienceZoomRadiusCurve", config.lot_radius);
    curve("InsideAmbienceZoomRadiusCurve", config.inside_radius);
    const std::string* ids = list->get("LayerIds");
    std::vector<std::string> missing;
    for (const std::string& id_lower : split_list(ids ? *ids : std::string())) {
        // Layers are keyed by their id's hash in the instance's high word.
        const auto it = by_high.find(instance_high_hash(id_lower));
        std::string error = "not found";
        std::optional<AmbienceLayer> layer;
        if (it != by_high.end()) {
            if (auto data = resources.read(it->second, error)) layer = AmbienceLayer::parse(id_lower, *data, error);
        }
        if (layer) config.layers.push_back(std::move(*layer));
        else missing.push_back(std::format("{} ({})", id_lower, error));
    }
    for (const auto& m : missing) warnings += (warnings.empty() ? "" : ", ") + m;
    return config;
}

} // namespace genie
