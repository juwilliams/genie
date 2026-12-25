#pragma once

#include "gfx/lighting.h"

#include <cstdint>
#include <string>
#include <vector>

namespace genie::gfx {

// All the lamps lit in the scene, sorted into square cells of ground so that
// a surface looks only at those that can reach it, however many there are
// (every street lamp of the neighborhood, every lot's windows and lamps).
struct LampCells {
    float origin[2] = {0, 0}; // scene x and z of the first cell's corner
    float size = 1;           // a cell's side
    int columns = 0, rows = 0;
    // Where each cell's lamps start in `lamps` (one more entry than there are
    // cells, the last being the end), then the lamps' numbers themselves.
    std::vector<uint32_t> starts;
    std::vector<uint32_t> lamps;
};
LampCells sort_lamps(const std::vector<PointLight>& lamps);

// The lamps as the renderers' shaders read them.
class LampGrid {
public:
    LampGrid() = default;
    LampGrid(const LampGrid&) = delete;
    LampGrid& operator=(const LampGrid&) = delete;
    ~LampGrid();

    // The lamps lit now (scene space); nothing is sent again while they stay
    // the same.
    void set(const std::vector<PointLight>& lamps);
    // For `program`, in use, made with with_lamps: its lamps, as bright as
    // the night is dark; none when `grid` is null.
    static void apply(unsigned program, const LampGrid* grid, const Lighting& lighting);

private:
    std::vector<PointLight> m_lamps;
    LampCells m_cells;
    unsigned m_buffers[2] = {0, 0}; // the lamps, their cells
};

// `source` with
//   vec3 lamp_light(vec3 world)
// put in after its #version line: the light of the lamps near a point.
std::string with_lamps(std::string source);

} // namespace genie::gfx
