#include "app/lot_levels.h"

#include <cmath>

namespace genie {

int LotLevels::direction_of(float x, float y)
{
    const float step = 6.28318531f / kDirections;
    return static_cast<int>(std::lround(std::atan2(y, x) / step)) & (kDirections - 1);
}

void LotLevels::direction_vector(int direction, float& x, float& y)
{
    const float angle = static_cast<float>(direction & (kDirections - 1)) * 6.28318531f / kDirections;
    x = std::cos(angle);
    y = std::sin(angle);
}

bool LotLevels::shown(const Piece& piece, int level, WallMode mode, int quadrant) const
{
    switch (piece.kind) {
    case Piece::Floor: return piece.level <= level;
    case Piece::Roof: return mode == WallMode::Roof && level >= top;
    case Piece::WallsUp: return piece.level < level || (piece.level == level && (mode == WallMode::Up || mode == WallMode::Roof));
    case Piece::WallsDown: return piece.level == level && mode == WallMode::Down;
    case Piece::WallsCut: return piece.level == level && mode == WallMode::Cutaway && piece.quadrant == (quadrant & (kDirections - 1));
    }
    return true;
}

void LotLevels::apply(std::span<gfx::ModelInstance> contents, int level, WallMode mode, int quadrant,
                      std::vector<bool>* cut_hidden) const
{
    if (cut_hidden) cut_hidden->assign(contents.size(), false);
    const std::vector<WallHeights>* heights = mode == WallMode::Down ? &down : mode == WallMode::Cutaway ? &cutaway[static_cast<size_t>(quadrant & (kDirections - 1))] : nullptr;
    for (size_t k = 0; k < contents.size(); ++k) {
        bool visible = true;
        if (k < content_level.size() && content_level[k] >= 0) visible = content_level[k] <= level;
        // Doors, windows and what hangs on walls go where their wall is cut down.
        if (visible && heights && k < content_spots.size()) {
            for (const WallSpot& spot : content_spots[k]) {
                const size_t line = static_cast<size_t>(spot.line);
                if (spot.line < 0 || line >= line_level.size() || line_level[line] != level || line >= heights->size()) continue;
                if ((*heights)[line].at(spot.t) < spot.height) {
                    visible = false;
                    if (cut_hidden) (*cut_hidden)[k] = true;
                }
            }
        }
        contents[k].visible = visible;
    }
    for (const Piece& piece : pieces) {
        if (piece.content < contents.size()) contents[piece.content].visible = shown(piece, level, mode, quadrant);
    }
}

std::vector<float> LotLevels::solid(int level, WallMode mode, int quadrant) const
{
    std::vector<float> out;
    for (const Piece& piece : pieces) {
        if (piece.kind != Piece::Roof && shown(piece, level, mode, quadrant)) out.insert(out.end(), piece.solid.begin(), piece.solid.end());
    }
    return out;
}

} // namespace genie
