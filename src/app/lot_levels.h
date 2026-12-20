#pragma once

#include "content/lot_architecture.h"
#include "gfx/model_renderer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace genie {

// The lot view's wall modes, as on the game's puck: walls down, walls
// cutaway, walls up, and walls up with the roof on.
enum class WallMode { Down, Cutaway, Up, Roof };

// Which of an open lot's models show for the floor being looked at and the
// wall mode: floors and objects above that floor are hidden, that floor's
// walls follow the wall mode, and the floors below keep their walls up.
struct LotLevels {
    // Camera directions the cutaway view is built for, evenly round the lot.
    static constexpr int kDirections = 16;
    // A piece of the lot's architecture, drawn as its own model.
    struct Piece {
        enum Kind : uint8_t {
            Floor,     // one level's floor tiles
            WallsUp,   // one level's walls, whole
            WallsDown, // the same walls lowered
            WallsCut,  // the same walls cut away for one camera direction
            Roof,      // the roofs and the gables under them
        };
        int model = -1;
        size_t content = 0; // index among the lot's instances
        int level = 0;      // index into the lot's grids
        Kind kind = Floor;
        int quadrant = 0;   // WallsCut only: the camera direction (0-7)
        std::vector<float> solid; // triangles (lot space, xyz) that block clicks; empty for roofs
    };
    std::vector<Piece> pieces;
    // Per lot instance: its level (-1: shown on every floor).
    std::vector<int> content_level;
    // Per lot instance: the places on walls it needs standing to be shown
    // (doors, windows, and what hangs on walls): the wall line, where along
    // it, and how tall the wall must be there.
    struct WallSpot {
        int line = -1;
        float t = 0;
        float height = 0;
    };
    std::vector<std::vector<WallSpot>> content_spots;
    // Per wall line, how tall it stands with walls down, and in cutaway for
    // each camera direction.
    std::vector<WallHeights> down;
    std::array<std::vector<WallHeights>, kDirections> cutaway;
    std::vector<int> line_level; // per wall line
    int ground = 0, top = 0;     // the ground level and the highest built one
    std::vector<float> floor_height; // per level, near the lot's middle (lot space)
    float center_x = 0, center_y = 0; // the lot's middle (lot space)

    int levels() const { return static_cast<int>(floor_height.size()); }
    // The nearest of kDirections camera directions (0 along +x, then
    // counterclockwise) to a camera seen from the lot's middle in the
    // direction (x, y) of the lot's plan, and that direction as a unit vector.
    static int direction_of(float x, float y);
    static void direction_vector(int direction, float& x, float& y);

    // Shows and hides the lot's instances (`contents`, in content order) for
    // looking at `level` in `mode` from camera direction `quadrant`. When
    // given, `cut_hidden` marks the contents hidden only because their wall
    // is cut down (a wall lamp there still lights the room).
    void apply(std::span<gfx::ModelInstance> contents, int level, WallMode mode, int quadrant,
               std::vector<bool>* cut_hidden = nullptr) const;
    // The triangles that block clicks in that view.
    std::vector<float> solid(int level, WallMode mode, int quadrant) const;

private:
    bool shown(const Piece& piece, int level, WallMode mode, int quadrant) const;
};

} // namespace genie
