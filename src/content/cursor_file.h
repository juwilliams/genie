#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

// One picture of a mouse cursor: RGBA8, top-down, and the hot spot (the pixel
// that points).
struct CursorFrame {
    int width = 0;
    int height = 0;
    int hot_x = 0;
    int hot_y = 0;
    std::vector<uint8_t> rgba;
};

// A cursor from a Windows .cur or .ani file. A .cur has one frame; an .ani
// plays `steps` in order, each showing frames[steps[i].frame] for its time.
struct CursorImage {
    struct Step {
        size_t frame = 0;
        double seconds = 0;
    };
    std::vector<CursorFrame> frames;
    std::vector<Step> steps; // empty for a still cursor
    bool animated() const { return steps.size() > 1; }
};

// Reads a .cur (or .ico) file: its largest picture. Pictures may be PNG or
// Windows bitmaps of 1, 4, 8, 24 or 32 bits with the AND mask.
std::optional<CursorFrame> decode_cur(std::span<const uint8_t> data, std::string& error);

// Reads a .cur or an .ani file (told apart by their first bytes).
std::optional<CursorImage> decode_cursor(std::span<const uint8_t> data, std::string& error);

} // namespace genie
