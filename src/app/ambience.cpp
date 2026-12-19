#include "app/ambience.h"

#include "app/sound_system.h"
#include "content/audio.h"
#include "content/hash.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {
namespace {
constexpr float kAudible = 0.003f;
} // namespace

AmbiencePlayer::~AmbiencePlayer() = default;

void AmbiencePlayer::load()
{
    if (m_loaded) return;
    m_loaded = true;
    std::string warnings;
    m_config = AmbienceConfig::load(m_resources, warnings);
    if (!warnings.empty()) log::warn("Ambience: {}", warnings);
    m_layers.clear();
    size_t scores = 0, loops = 0;
    for (const AmbienceLayer& l : m_config.layers) {
        LayerState s;
        s.layer = &l;
        if (l.has_score()) {
            s.score = score(l.score_group, l.score_name);
            if (s.score) ++scores;
        }
        if (l.has_loop()) ++loops;
        m_layers.push_back(std::move(s));
    }
    log::info("Ambience: {} layers ({} scores, {} loops)", m_layers.size(), scores, loops);
}

size_t AmbiencePlayer::layer_count()
{
    load();
    return m_layers.size();
}

const AmbienceScore* AmbiencePlayer::score(uint32_t group, const std::string& name)
{
    const std::string key = std::format("{:08X}/{}", group, name);
    auto it = m_scores.find(key);
    if (it == m_scores.end()) {
        std::optional<AmbienceScore> parsed;
        std::string error;
        // A score is a text file stored as an audio resource, keyed by its name.
        const ResourceKey rk{type_ids::Audio, group, instance_hash(name), instance_high_hash(name)};
        if (auto data = m_resources.read(rk, error)) parsed = AmbienceScore::parse(*data, error);
        if (!parsed) log::warn("Ambience score {}: {}", name, error);
        it = m_scores.emplace(key, std::move(parsed)).first;
    }
    return it->second ? &*it->second : nullptr;
}

float AmbiencePlayer::primitive(const std::string& name, const AmbienceScene& scene) const
{
    using W = AmbienceScene::Where;
    if (name == "islot") return scene.where == W::Lot ? 1.0f : 0.0f;
    if (name == "isneighborhood") return scene.where == W::Neighborhood ? 1.0f : 0.0f;
    if (name == "lightofday") return scene.light_of_day;
    if (name == "zoom") return scene.zoom;
    if (name == "outsideness") return scene.outsideness;
    if (name == "isflora") return scene.flora ? 1.0f : 0.0f;
    if (name == "iswater") return scene.water ? 1.0f : 0.0f;
    if (name == "isempty") return scene.empty ? 1.0f : 0.0f;
    if (name == "isinside") return scene.inside ? 1.0f : 0.0f;
    if (name == "isoutside") return scene.outsideness > 0.0f ? 1.0f : 0.0f;
    if (name == "istombstone") return scene.tombstone ? 1.0f : 0.0f;
    if (name == "isterrain") return 1.0f;
    return -1.0f; // not known
}

float AmbiencePlayer::layer_gain(const AmbienceLayer& layer, const AmbienceScene& scene) const
{
    if (scene.where == AmbienceScene::Where::None) return 0.0f;
    float gain = 1.0f;
    for (const auto& t : layer.enabled) {
        float v = primitive(t.primitive, scene);
        if (v < 0) return 0.0f;
        if (!t.curve.empty()) {
            const auto c = layer.curves.find(t.curve);
            if (c != layer.curves.end()) v = c->second(v);
            gain *= std::max(0.0f, v);
        }
        if (v <= 0.0f) return 0.0f;
    }
    // Sounds come from the parts of the scene around the listener that have
    // all of the AND kinds and none of the NOT kinds.
    for (const auto& p : layer.and_partitions)
        if (primitive(p, scene) <= 0.0f) return 0.0f;
    for (const auto& p : layer.not_partitions) {
        if (p == "isinside") {
            if (scene.outsideness <= 0.02f) return 0.0f; // nothing outdoors to hear it from
        } else if (primitive(p, scene) > 0.0f) {
            return 0.0f;
        }
    }
    return gain;
}

float AmbiencePlayer::terms_gain(const AmbienceLayer& layer, const std::vector<AmbienceLayer::Term>& terms, const AmbienceScene& scene) const
{
    float gain = 1.0f;
    for (const auto& t : terms) {
        float v = primitive(t.primitive, scene);
        if (v < 0) continue;
        if (!t.curve.empty()) {
            const auto c = layer.curves.find(t.curve);
            if (c != layer.curves.end()) v = c->second(v);
        }
        gain *= std::clamp(v, 0.0f, 1.0f);
    }
    return gain;
}

void AmbiencePlayer::update(double dt, const AmbienceScene& scene)
{
    load();
    m_time += dt;
    AudioMixer& mixer = m_sound.mixer();
    if (!mixer.is_open()) return;
    for (LayerState& s : m_layers) {
        const AmbienceLayer& l = *s.layer;
        const float gain = layer_gain(l, scene);
        const bool water_layer = std::find(l.and_partitions.begin(), l.and_partitions.end(), "iswater") != l.and_partitions.end();
        s.pan = water_layer ? scene.water_pan : 0.0f;

        // The looping bed: its volume glides toward where the scene puts it
        // (slowly, as the game's lerp steps say; quickly when the layer turns off).
        if (l.has_loop()) {
            s.loop_target = gain > 0 ? gain * terms_gain(l, l.loop_volume, scene) : 0.0f;
            const float steps = s.loop_target > 0 ? l.loop_lerp_steps : std::min(l.loop_lerp_steps, 30.0f);
            const float rate = std::min(1.0f, static_cast<float>(dt) * 30.0f / steps);
            s.loop_level += (s.loop_target - s.loop_level) * rate;
            if (s.loop_voice && !mixer.playing(s.loop_voice)) s.loop_voice = 0;
            const float pan = l.loop_2d ? 0.0f : s.pan * 0.6f;
            if (s.loop_level > kAudible) {
                if (!s.loop_voice) {
                    s.loop_voice = m_sound.play_event(instance_hash(l.loop_name), AudioMixer::Bus::Ambience, s.loop_level, pan, true);
                    if (!s.loop_voice) s.loop_level = 0; // no such sound: don't retry every frame at full level
                } else {
                    mixer.set_voice_volume(s.loop_voice, s.loop_level, pan);
                }
            } else if (s.loop_voice && s.loop_target <= 0) {
                mixer.stop(s.loop_voice, 0.25f);
                s.loop_voice = 0;
            }
        }

        // The one-shot sounds of the layer's score.
        std::erase_if(s.playing, [&](const Playing& p) { return !mixer.playing(p.voice); });
        if (s.score) {
            s.score_volume = gain > 0 ? gain * terms_gain(l, l.score_volume, scene) : 0.0f;
            if (s.score_volume > 0.01f) {
                run_score(s, m_time);
            } else {
                s.pending.clear();
                s.next_bar = 0;
            }
        }
    }
}

void AmbiencePlayer::run_score(LayerState& s, double now)
{
    const AmbienceScore& sc = *s.score;
    const float bar = sc.bar_seconds();
    if (s.next_bar <= 0) {
        // Starting: begin anywhere in the grid, and a little later than now so
        // every layer doesn't speak up at once.
        s.window_column = std::uniform_int_distribution<int>(0, std::max(0, sc.columns - sc.window_columns))(m_rng);
        s.window_row = std::uniform_int_distribution<int>(0, std::max(0, sc.rows - sc.window_rows))(m_rng);
        s.next_bar = now + std::uniform_real_distribution<double>(0.2, bar)(m_rng);
    }
    if (now >= s.next_bar) {
        s.next_bar = std::max(s.next_bar + bar, now + bar * 0.5);
        // The window wanders over the grid, so the sounds heard change slowly.
        auto wander = [&](int at, int step, int size, int window) {
            if (step > 0) at += std::uniform_int_distribution<int>(-step, step)(m_rng);
            return std::clamp(at, 0, std::max(0, size - window));
        };
        s.window_column = wander(s.window_column, sc.step_columns, sc.columns, sc.window_columns);
        s.window_row = wander(s.window_row, sc.step_rows, sc.rows, sc.window_rows);

        std::vector<int> cells, chosen;
        std::uniform_int_distribution<int> percent(0, 99);
        for (int r = s.window_row; r < std::min(sc.rows, s.window_row + sc.window_rows); ++r) {
            for (int c = s.window_column; c < std::min(sc.columns, s.window_column + sc.window_columns); ++c) {
                const auto* cell = sc.cell(c, r);
                if (cell && !cell->clip.empty()) cells.push_back(r * sc.columns + c);
            }
        }
        if (cells.empty()) return;
        std::shuffle(cells.begin(), cells.end(), m_rng);
        auto busy = [&](int cell) {
            const int col = cell % sc.columns, row = cell / sc.columns;
            auto excluded = [&](int other) {
                if (other == cell) return true;
                for (const auto& [ec, er] : sc.cells[static_cast<size_t>(other)].exclusions)
                    if (ec == col && er == row) return true;
                for (const auto& [ec, er] : sc.cells[static_cast<size_t>(cell)].exclusions)
                    if (ec == other % sc.columns && er == other / sc.columns) return true;
                return false;
            };
            for (const auto& p : s.playing)
                if (excluded(p.cell)) return true;
            for (const auto& p : s.pending)
                if (excluded(p.cell)) return true;
            for (int c : chosen)
                if (excluded(c)) return true;
            return false;
        };
        int room = sc.max_playing - static_cast<int>(s.playing.size() + s.pending.size());
        for (int cell : cells) {
            if (room <= 0) break;
            if (percent(m_rng) >= sc.cells[static_cast<size_t>(cell)].probability || busy(cell)) continue;
            chosen.push_back(cell);
            --room;
        }
        // The score keeps at least its minimum going.
        if (chosen.empty() && static_cast<int>(s.playing.size() + s.pending.size()) < sc.min_playing) {
            for (int cell : cells) {
                if (busy(cell)) continue;
                chosen.push_back(cell);
                break;
            }
        }
        const double beat = bar / static_cast<double>(sc.beats_per_bar);
        for (int cell : chosen) {
            const auto& c = sc.cells[static_cast<size_t>(cell)];
            double delay = c.delay_beats * beat;
            if (c.random_delay) delay = std::uniform_real_distribution<double>(0.0, std::max(delay, 0.0) + 1e-6)(m_rng);
            delay += std::uniform_real_distribution<double>(0.0, bar * 0.9)(m_rng);
            s.pending.push_back({now + delay, cell});
        }
    }
    for (size_t i = 0; i < s.pending.size();) {
        if (s.pending[i].at <= now) {
            const int cell = s.pending[i].cell;
            s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
            start_cell(s, cell);
        } else {
            ++i;
        }
    }
}

void AmbiencePlayer::start_cell(LayerState& s, int cell)
{
    const AmbienceScore& sc = *s.score;
    const auto& c = sc.cells[static_cast<size_t>(cell)];
    const auto key = m_sound.library().named_audio(c.clip);
    if (!key) {
        log::debug("Ambience clip {} not found", c.clip);
        return;
    }
    float volume = sc.volume * c.volume * s.score_volume;
    if (c.random_volume) volume *= std::uniform_real_distribution<float>(0.65f, 1.0f)(m_rng);
    float pan = c.pan;
    if (!s.layer->score_2d) {
        // Placed somewhere around the listener; toward the water for water layers.
        if (c.random_pan) pan = std::uniform_real_distribution<float>(-0.85f, 0.85f)(m_rng);
        pan = std::clamp(pan * 0.7f + s.pan * 0.5f, -1.0f, 1.0f);
    }
    const int semitones = std::uniform_int_distribution<int>(c.pitch_low, std::max(c.pitch_low, c.pitch_high))(m_rng);
    const float pitch = std::pow(2.0f, static_cast<float>(semitones) / 12.0f);
    const int voice = m_sound.play_clip(*key, AudioMixer::Bus::Ambience, volume, pan, false, pitch);
    if (voice) s.playing.push_back({voice, cell});
}

void AmbiencePlayer::stop(float fade_seconds)
{
    AudioMixer& mixer = m_sound.mixer();
    for (LayerState& s : m_layers) {
        if (s.loop_voice) mixer.stop(s.loop_voice, fade_seconds);
        for (const auto& p : s.playing) mixer.stop(p.voice, fade_seconds);
        s.loop_voice = 0;
        s.loop_level = s.loop_target = 0;
        s.playing.clear();
        s.pending.clear();
        s.next_bar = 0;
    }
}

std::string AmbiencePlayer::describe() const
{
    std::string out;
    for (const LayerState& s : m_layers) {
        const float level = std::max(s.loop_level, s.score ? s.score_volume : 0.0f);
        if (level <= 0.01f) continue;
        out += std::format("{}{} {:.2f}", out.empty() ? "" : ", ", s.layer->name, level);
    }
    return out.empty() ? "silent" : out;
}

} // namespace genie
