#pragma once

#include "content/ambience.h"

#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

class SoundSystem;

// What the ambience hears around the camera, as the game's ambience
// primitives name it. The views fill it in each frame.
struct AmbienceScene {
    enum class Where { None, Neighborhood, Lot };
    Where where = Where::None;
    float light_of_day = 0.4f; // time of day, 0 (midnight) .. 1
    float zoom = 0.5f;         // 0 zoomed all the way out .. 1 all the way in
    float outsideness = 1.0f;  // how much of what's around the camera is outdoors
    // What is near the camera (within the game's ambience radius).
    bool flora = true;
    bool water = false;
    bool empty = true;   // open ground, no buildings or trees
    bool inside = false; // some of it is indoors
    bool tombstone = false;
    float water_pan = 0; // which side the water is on, -1 (left) .. 1 (right)
    float flora_pan = 0;
};

// The game's ambience: the layers in its sound settings (birds by day,
// crickets and owls at night, wind over the neighborhood, water, frogs),
// each heard when its conditions hold, as looping beds and as one-shot
// sounds that the layer's score sprinkles over time.
class AmbiencePlayer {
public:
    AmbiencePlayer(SoundSystem& sound, const ResourceIndex& resources) : m_sound(sound), m_resources(resources) {}
    ~AmbiencePlayer();

    // Call once a frame with what the camera hears; `dt` in real seconds.
    void update(double dt, const AmbienceScene& scene);
    // Fades everything out (leaving the game, a menu without ambience).
    void stop(float fade_seconds = 1.0f);

    size_t layer_count();
    // For the log: which layers are heard now ("LotDay 0.62, ...").
    std::string describe() const;

private:
    struct Pending {
        double at = 0;
        int cell = 0;
    };
    struct Playing {
        int voice = 0;
        int cell = 0;
    };
    struct LayerState {
        const AmbienceLayer* layer = nullptr;
        const AmbienceScore* score = nullptr; // null if it has none or it couldn't be read
        float score_volume = 0;
        double next_bar = 0;
        int window_column = 0, window_row = 0;
        std::vector<Pending> pending;
        std::vector<Playing> playing;
        int loop_voice = 0;
        float loop_level = 0;  // where its volume is now
        float loop_target = 0; // where it is heading
        float pan = 0;
    };

    void load();
    const AmbienceScore* score(uint32_t group, const std::string& name);
    float primitive(const std::string& name, const AmbienceScene& scene) const;
    // The layer's gain from its enabled primitives and its surroundings; 0 if it's off.
    float layer_gain(const AmbienceLayer& layer, const AmbienceScene& scene) const;
    float terms_gain(const AmbienceLayer& layer, const std::vector<AmbienceLayer::Term>& terms, const AmbienceScene& scene) const;
    void run_score(LayerState& s, double now);
    void start_cell(LayerState& s, int cell);

    SoundSystem& m_sound;
    const ResourceIndex& m_resources;
    bool m_loaded = false;
    AmbienceConfig m_config;
    std::unordered_map<std::string, std::optional<AmbienceScore>> m_scores; // by group and name
    std::vector<LayerState> m_layers;
    double m_time = 0;
    std::mt19937 m_rng{std::random_device{}()};
};

} // namespace genie
