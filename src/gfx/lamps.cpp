#include "gfx/lamps.h"

#include "gfx/gl.h"

#include <algorithm>
#include <cmath>

namespace genie::gfx {
namespace {

constexpr float kCellSize = 8.0f;
constexpr int kMaxCells = 256; // along each side
constexpr unsigned kLampBinding = 0, kCellBinding = 1;

const char* const kLampGlsl = R"(
layout(std430, binding = 0) readonly buffer LampList { vec4 lamp_list[]; }; // for each: place and reach, then strength
layout(std430, binding = 1) readonly buffer LampCellList { uint lamp_cells[]; };
uniform vec4 u_lamp_grid; // corner, cell size, brightness
uniform ivec2 u_lamp_cells;
vec3 lamp_light(vec3 world) {
    if (u_lamp_cells.x == 0) return vec3(0.0);
    ivec2 cell = ivec2(floor((world.xz - u_lamp_grid.xy) / u_lamp_grid.z));
    if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, u_lamp_cells))) return vec3(0.0);
    int at = cell.y * u_lamp_cells.x + cell.x;
    int lamps = u_lamp_cells.x * u_lamp_cells.y + 1;
    float light = 0.0;
    for (uint i = lamp_cells[at]; i < lamp_cells[at + 1]; ++i) {
        uint which = lamp_cells[lamps + int(i)] * 2u;
        vec4 lamp = lamp_list[which];
        float fall = clamp(1.0 - length(lamp.xyz - world) / lamp.w, 0.0, 1.0);
        light += fall * fall * lamp_list[which + 1u].x;
    }
    return vec3(1.0, 0.82, 0.58) * (0.9 * u_lamp_grid.w * light);
}
)";

} // namespace

LampCells sort_lamps(const std::vector<PointLight>& lamps)
{
    LampCells out;
    if (lamps.empty()) return out;
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    for (const PointLight& l : lamps) {
        const float at[2] = {l.position.x, l.position.z};
        for (int a = 0; a < 2; ++a) {
            lo[a] = std::min(lo[a], at[a] - l.radius);
            hi[a] = std::max(hi[a], at[a] + l.radius);
        }
    }
    out.origin[0] = lo[0];
    out.origin[1] = lo[1];
    out.size = std::max(kCellSize, std::max(hi[0] - lo[0], hi[1] - lo[1]) / static_cast<float>(kMaxCells - 1));
    out.columns = static_cast<int>((hi[0] - lo[0]) / out.size) + 1;
    out.rows = static_cast<int>((hi[1] - lo[1]) / out.size) + 1;
    const auto each_cell = [&](const PointLight& l, const auto& take) {
        const auto cell = [&](float v, int axis, int count) {
            return std::clamp(static_cast<int>((v - out.origin[axis]) / out.size), 0, count - 1);
        };
        const int x0 = cell(l.position.x - l.radius, 0, out.columns), x1 = cell(l.position.x + l.radius, 0, out.columns);
        const int y0 = cell(l.position.z - l.radius, 1, out.rows), y1 = cell(l.position.z + l.radius, 1, out.rows);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) take(static_cast<size_t>(y) * static_cast<size_t>(out.columns) + static_cast<size_t>(x));
        }
    };
    // How many each cell has, then where each starts, then the lamps.
    out.starts.assign(static_cast<size_t>(out.columns) * static_cast<size_t>(out.rows) + 1, 0);
    for (const PointLight& l : lamps) each_cell(l, [&](size_t c) { ++out.starts[c + 1]; });
    for (size_t c = 1; c < out.starts.size(); ++c) out.starts[c] += out.starts[c - 1];
    out.lamps.resize(out.starts.back());
    std::vector<uint32_t> next(out.starts.begin(), out.starts.end() - 1);
    for (size_t i = 0; i < lamps.size(); ++i) each_cell(lamps[i], [&](size_t c) { out.lamps[next[c]++] = static_cast<uint32_t>(i); });
    return out;
}

LampGrid::~LampGrid()
{
    if (m_buffers[0]) gl::DeleteBuffers(2, m_buffers);
}

void LampGrid::set(const std::vector<PointLight>& lamps)
{
    const bool same = std::ranges::equal(lamps, m_lamps, [](const PointLight& a, const PointLight& b) {
        return a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z && a.radius == b.radius &&
            a.strength == b.strength;
    });
    if (same) return;
    m_lamps = lamps;
    m_cells = sort_lamps(lamps);
    if (lamps.empty()) return;
    if (!m_buffers[0]) gl::GenBuffers(2, m_buffers);
    std::vector<float> list;
    list.reserve(lamps.size() * 8);
    for (const PointLight& l : lamps) list.insert(list.end(), {l.position.x, l.position.y, l.position.z, l.radius, l.strength, 0, 0, 0});
    std::vector<uint32_t> cells = m_cells.starts;
    cells.insert(cells.end(), m_cells.lamps.begin(), m_cells.lamps.end());
    gl::BindBuffer(gl::SHADER_STORAGE_BUFFER, m_buffers[0]);
    gl::BufferData(gl::SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(list.size() * sizeof(float)), list.data(), gl::DYNAMIC_DRAW);
    gl::BindBuffer(gl::SHADER_STORAGE_BUFFER, m_buffers[1]);
    gl::BufferData(gl::SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(cells.size() * sizeof(uint32_t)), cells.data(), gl::DYNAMIC_DRAW);
    gl::BindBuffer(gl::SHADER_STORAGE_BUFFER, 0);
}

void LampGrid::apply(unsigned program, const LampGrid* grid, const Lighting& lighting)
{
    const bool lit = grid && !grid->m_lamps.empty() && lighting.night > 0.01f;
    const int cells = gl::GetUniformLocation(program, "u_lamp_cells");
    if (!lit) {
        gl::Uniform2i(cells, 0, 0);
        return;
    }
    const LampCells& c = grid->m_cells;
    gl::BindBufferBase(gl::SHADER_STORAGE_BUFFER, kLampBinding, grid->m_buffers[0]);
    gl::BindBufferBase(gl::SHADER_STORAGE_BUFFER, kCellBinding, grid->m_buffers[1]);
    gl::Uniform2i(cells, c.columns, c.rows);
    gl::Uniform4f(gl::GetUniformLocation(program, "u_lamp_grid"), c.origin[0], c.origin[1], c.size, lighting.night);
}

std::string with_lamps(std::string source)
{
    const size_t eol = source.find('\n');
    source.insert(eol == std::string::npos ? source.size() : eol + 1, kLampGlsl);
    return source;
}

} // namespace genie::gfx
