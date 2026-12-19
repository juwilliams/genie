#pragma once

#include "content/resource_index.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace genie {

namespace type_ids {
// The sound engine's settings (Misc.package): the ambience layers, their
// list, the listener and mixer settings, as XML property sets.
inline constexpr uint32_t SoundSettings = 0xEBFEE33F;
} // namespace type_ids

namespace group_ids {
inline constexpr uint32_t SoundSettings = 0x4C1940C5;
} // namespace group_ids

// A piecewise-linear curve from the ambience settings: "x0,y0,x1,y1,...".
// Below the first point it holds the first y, above the last the last y.
struct AmbienceCurve {
    std::vector<std::pair<float, float>> points;
    float operator()(float x) const;
    bool empty() const { return points.empty(); }
    static AmbienceCurve parse(std::string_view text);
};

// A "score": the game's tracker-like list of one-shot ambient sounds (birds,
// dogs, wind, frogs), as a text file stored as an audio resource. Its cells
// form a grid; a window of the grid wanders over it, and every bar each cell
// in the window may play its clip (with a chance, a volume, a pan and a pitch
// range), unless a cell it excludes is playing.
struct AmbienceScore {
    struct Cell {
        std::string clip;      // file name without ".xa"; empty for an empty cell
        float volume = 1;      // 0..1 (the file's 0..1024)
        bool random_volume = false;
        float pan = 0;         // -1..1 (the file's 0..1024, 512 the middle)
        bool random_pan = false;
        float delay_beats = 0;
        bool random_delay = false;
        int probability = 0;   // percent a bar
        int pitch_low = 0, pitch_high = 0; // semitones
        std::vector<std::pair<int, int>> exclusions; // cells (column, row) that mustn't play with it
    };
    float volume = 1;          // the whole score's, 0..1
    int min_playing = 0, max_playing = 1;
    int rows = 0, columns = 0;
    float tempo = 60;          // beats a minute
    int beats_per_bar = 4;
    int window_columns = 1, window_rows = 1; // the part of the grid that can play
    int step_columns = 1, step_rows = 1;     // how far the window may move each bar
    std::vector<Cell> cells;   // rows * columns, a row at a time

    const Cell* cell(int column, int row) const;
    float bar_seconds() const { return tempo > 0 ? 60.0f * static_cast<float>(beats_per_bar) / tempo : 4.0f; }
    static std::optional<AmbienceScore> parse(std::span<const uint8_t> data, std::string& error);
};

// One ambience layer ("LotDay", "NHWindLoop", ...): when it is heard, and
// what: one-shot sounds from a score ("freshness") and/or a looping sound.
struct AmbienceLayer {
    // A volume factor: a primitive's value ("zoom", "outsideness", "lightofday"),
    // through one of the layer's curves if one is named after it.
    struct Term {
        std::string primitive;
        std::string curve; // empty: the primitive's value as it is
    };
    std::string id;   // as the layer list names it ("LotDayLoop")
    std::string name; // its own Name
    // Enabled: a scene primitive ("islot", "isneighborhood"), or "lightofday"
    // followed by a curve that must be above 0 (its value scales the volume too).
    std::vector<Term> enabled;
    std::vector<std::string> and_partitions; // all must be near the listener ("isflora", "iswater")
    std::vector<std::string> not_partitions; // none may be ("isinside")
    std::unordered_map<std::string, AmbienceCurve> curves;

    // One-shot sounds: the score `score_name` among the audio in `score_group`.
    uint32_t score_group = 0;
    std::string score_name;
    std::vector<Term> score_volume;
    float score_min_distance = 0;
    bool score_2d = false;

    // A looping sound event, such as "lot_outside_lp".
    std::string loop_name;
    std::vector<Term> loop_volume;
    float loop_lerp_steps = 30; // how slowly its volume follows (frames at 30 a second)
    bool loop_2d = false;

    bool has_score() const { return !score_name.empty(); }
    bool has_loop() const { return !loop_name.empty(); }
    static std::optional<AmbienceLayer> parse(std::string id, std::span<const uint8_t> data, std::string& error);
};

// The ambience settings: the layers in the order the game lists them, and
// how far around the listener their surroundings are looked for.
struct AmbienceConfig {
    std::vector<AmbienceLayer> layers;
    AmbienceCurve hood_radius{{{0, 160}, {1, 150}}}; // by zoom, neighborhood units
    AmbienceCurve lot_radius{{{0, 20}, {1, 8}}};      // by zoom, tiles
    AmbienceCurve inside_radius{{{0, 20}, {1, 4}}};

    // Reads the layer list and every layer it names; empty if the game has none.
    static AmbienceConfig load(const ResourceIndex& resources, std::string& warnings);
};

} // namespace genie
