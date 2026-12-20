#include "content/lot_roof.h"

#include "content/property_set.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace genie {
namespace {

constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr float kThicknessTop = 0.075f;
constexpr float kThicknessInner = 0.15f;
constexpr float kThicknessTotal = kThicknessTop + kThicknessInner;
constexpr float kTileSize = 0.5f;
constexpr float kDiagonalScale = 0.7071067811865475f;
constexpr float kAtlasYOffset = 2.0f / 512.0f;
constexpr float kAtlasCell = 102.0f / 512.0f; // the top texture is a 5x5 atlas of shingle pieces
constexpr float kBias = 0.0001f;

struct V2 {
    float x = 0, y = 0;
};
V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
V2 operator*(V2 a, float k) { return {a.x * k, a.y * k}; }
float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
float length(V2 a) { return std::sqrt(dot(a, a)); }
V2 normalized(V2 a)
{
    const float l = length(a);
    return l > 1e-5f ? a * (1 / l) : V2{};
}

struct V3 {
    float x = 0, y = 0, z = 0; // lot space, z up
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }

// Rounds half to even, like the game's tools.
int round_even(float v) { return static_cast<int>(std::nearbyint(v)); }

void add_triangle(LotMesh& m, const V3& a, const V3& b, const V3& c, const float ua[2], const float ub[2], const float uc[2])
{
    const V3 e1 = b - a, e2 = c - a;
    V3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
    const float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    n = l > 0 ? n * (1 / l) : V3{0, 0, 1};
    const uint32_t base = static_cast<uint32_t>(m.vertices.size() / 8);
    for (auto [p, uv] : {std::pair{a, ua}, std::pair{b, ub}, std::pair{c, uc}}) {
        m.vertices.insert(m.vertices.end(), {p.x, p.y, p.z, n.x, n.y, n.z, uv[0], uv[1]});
    }
    m.indices.insert(m.indices.end(), {base, base + 1, base + 2});
}

// ---- Shingle tiles ----

enum class TileBase : uint8_t { Normal, LeftEdge, SmallLeftEdge, LeftToTop, Top, TopToRight, SmallRightEdge, RightEdge, Empty };
enum class TileJoin : uint8_t { None, SmallLeft, SmallRight, Bottom, Left, Right };

// Which quarters (triangles toward each side) of a tile are cut away.
enum Cut : uint8_t {
    CutNone = 0,
    CutTop = 1,
    CutRight = 2,
    CutBottom = 4,
    CutLeft = 8,
    CutTopRight = CutTop | CutRight,
    CutTopLeft = CutTop | CutLeft,
    CutBottomRight = CutBottom | CutRight,
    CutBottomLeft = CutBottom | CutLeft,
    CutAll = 15,
};

struct AtlasIndex {
    int index;
    bool flip = false;
};

// Atlas piece per tile base and the join drawn on it; -1 = nothing.
constexpr AtlasIndex kAtlas[9][6] = {
    {{9}, {15, true}, {15}, {13}, {2}, {16}},
    {{20}, {-1}, {-1}, {12}, {-1}, {-1}},
    {{21}, {6}, {-1}, {17}, {-1}, {10}},
    {{8}, {7}, {-1}, {3}, {11, true}, {11}},
    {{22}, {18, true}, {18}, {23}, {11, true}, {11}},
    {{8, true}, {-1}, {7, true}, {3, true}, {11, true}, {11}},
    {{14}, {-1}, {6, true}, {17, true}, {10, true}, {-1}},
    {{1}, {-1}, {-1}, {12, true}, {-1}, {-1}},
    {{-1}, {-1}, {-1}, {-1}, {-1}, {-1}},
};

uint8_t base_cut(TileBase b)
{
    switch (b) {
    case TileBase::LeftEdge: return CutTopLeft;
    case TileBase::RightEdge: return CutTopRight;
    case TileBase::Empty: return CutAll;
    default: return CutNone;
    }
}

uint8_t rotate_cut(uint8_t cut, int dir)
{
    if (dir == 0) return cut;
    return static_cast<uint8_t>((cut >> dir) | ((cut << (4 - dir)) & CutAll));
}

struct Tile {
    TileBase base = TileBase::Empty;
    TileJoin join = TileJoin::None;
    uint8_t cut = CutAll;

    explicit Tile(TileBase b = TileBase::Empty) : base(b), cut(base_cut(b)) {}

    void add_join(TileJoin incoming)
    {
        if (incoming > join && kAtlas[static_cast<int>(base)][static_cast<int>(incoming)].index != -1) join = incoming;
    }
    void remove() { cut = CutAll; }
    // Cuts away what the other tile (turned by `dir` quarters) keeps.
    void cut_with(uint8_t other, int dir) { cut |= CutAll ^ rotate_cut(other, dir); }
    AtlasIndex atlas() const { return kAtlas[static_cast<int>(base)][static_cast<int>(join)]; }
    int overlap_priority() const
    {
        if (cut == CutAll) return -1;
        switch (base) {
        case TileBase::Normal: return 4;
        case TileBase::SmallLeftEdge:
        case TileBase::SmallRightEdge: return 3;
        case TileBase::Top: return 2;
        case TileBase::LeftToTop:
        case TileBase::TopToRight: return 1;
        default: return 0;
        }
    }
    void add_joins_from(const Tile& t)
    {
        if (t.join != TileJoin::None) add_join(t.join);
    }
};

enum class EdgeEnd { Normal, Flat, FlatShort };

struct RoofShape;

// One sloped side of a roof: a quad from its eave (bl -> br) up to its ridge
// (tl, tr), covered with a grid of tiles that starts at the ridge.
class RoofEdge {
public:
    RoofEdge(float height, float slope, V2 bl, V2 br, V2 tr, V2 tl, EdgeEnd l_end = EdgeEnd::Normal, EdgeEnd r_end = EdgeEnd::Normal,
        int top_overhang = 0, bool pagoda = false)
        : m_height(height), m_slope(slope), m_tl(tl), m_l_end(l_end), m_r_end(r_end), m_top_overhang(top_overhang), m_pagoda(pagoda)
    {
        V2 yn = tl - bl, xn = br - bl;
        const float x_dist = length(xn), y_dist = length(yn);
        yn = normalized(yn);
        xn = normalized(xn);
        if (dot(yn, yn) < 0.5f) yn = {-xn.y, xn.x};
        if (dot(xn, xn) < 0.5f) xn = {yn.y, -yn.x};
        m_xn = xn;
        m_yn = yn;
        m_b = dot(yn, bl);
        m_r = dot(xn, br);
        m_t = dot(yn, tr);
        m_l = dot(xn, tl);

        const bool diagonal = std::abs(xn.x) < 0.9f && std::abs(xn.y) < 0.9f;
        m_tile_size = diagonal ? kDiagonalScale * kTileSize : kTileSize;
        if (diagonal) m_slope *= kDiagonalScale;
        m_overhang = (diagonal ? 2 : 1) + (pagoda ? 2 : 0);
        m_w = round_even(x_dist / m_tile_size) + (l_end == EdgeEnd::FlatShort ? 0 : m_overhang) + (r_end == EdgeEnd::FlatShort ? 0 : m_overhang);
        m_h = round_even(y_dist / m_tile_size) + m_overhang;
        m_w = std::max(m_w, 0);
        m_h = std::max(m_h, 0);
        init_tiles();
    }

    float height_at(float x, float y) const
    {
        const V2 p{x, y};
        const float dx = dot(p, m_xn), dy = dot(p, m_yn);
        if (dx < m_l || dx > m_r || dy < m_b || dy > m_t) return kInf;
        const float y_dist = dy - m_b;
        // Hipped ends also cut off 45 degrees from each side.
        if ((m_l_end == EdgeEnd::Normal && dx - m_l < y_dist) || (m_r_end == EdgeEnd::Normal && m_r - dx < y_dist)) return kInf;
        if (m_pagoda) {
            const float from_bottom = y_dist / m_tile_size + static_cast<float>(m_overhang);
            const float intersect_y = static_cast<float>(m_h - 2);
            const float a = (static_cast<float>(m_h - (m_overhang + 2)) * m_slope) / (intersect_y * intersect_y);
            return a * from_bottom * from_bottom + m_height;
        }
        return y_dist * (m_slope / m_tile_size) + m_height;
    }

    bool intersect(RoofEdge& other);
    void remove_tiles_under(const RoofShape& other);
    void build(LotMesh& top, LotMesh& edges, LotMesh& trim, LotMesh& under) const;

private:
    Tile* tile(int x, int y)
    {
        if (x < 0 || y < 0 || x >= m_w || y >= m_h) return nullptr;
        return &m_tiles[static_cast<size_t>(y * m_w + x)];
    }
    void cut_using(const Tile& other, int x, int y, int dir)
    {
        if (Tile* t = tile(x, y)) t->cut_with(other.cut, dir);
    }
    bool is_overhang(int x, int y) const
    {
        return (x < m_overhang && m_l_end != EdgeEnd::FlatShort) || (x >= m_w - m_overhang && m_r_end != EdgeEnd::FlatShort) ||
            y >= m_h - m_overhang || y < m_top_overhang;
    }
    bool is_overhang_x(int x) const
    {
        return (x < m_overhang && m_l_end != EdgeEnd::FlatShort) || (x >= m_w - m_overhang && m_r_end != EdgeEnd::FlatShort);
    }
    int left_extra() const { return m_l_end == EdgeEnd::FlatShort ? 0 : m_overhang; }
    int right_extra() const { return m_r_end == EdgeEnd::FlatShort ? 0 : m_overhang; }

    void init_tiles()
    {
        m_tiles.assign(static_cast<size_t>(m_w * m_h), Tile{});
        int mid = 0;
        if (m_r_end == EdgeEnd::Normal && m_l_end == EdgeEnd::Normal) mid = m_w / 2;
        else if (m_l_end == EdgeEnd::Normal) mid = m_w;
        for (int y = 0; y < m_h; ++y) {
            for (int x = 0; x < m_w; ++x) {
                Tile& t = *tile(x, y);
                const int side = x + y;
                const int oside = (m_w - 1 - x) + y;
                if (m_l_end == EdgeEnd::Normal && x < mid && side <= m_h) {
                    if (side == m_h) t = Tile(y != 0 ? TileBase::SmallLeftEdge : TileBase::LeftToTop);
                    else if (side == m_h - 1) t = Tile(TileBase::LeftEdge);
                    else t = Tile(TileBase::Empty);
                    continue;
                }
                if (m_r_end == EdgeEnd::Normal && x >= mid && oside <= m_h) {
                    if (oside == m_h) t = Tile(y != 0 ? TileBase::SmallRightEdge : TileBase::TopToRight);
                    else if (oside == m_h - 1) t = Tile(TileBase::RightEdge);
                    else t = Tile(TileBase::Empty);
                    continue;
                }
                t = Tile(y == 0 ? TileBase::Top : TileBase::Normal);
            }
        }
    }

    float pagoda_slope_at(int y_tile) const
    {
        const float from_bottom = static_cast<float>(m_h - y_tile);
        const float height_intersect = static_cast<float>(m_h - (m_overhang + 2)) * m_slope;
        const float intersect_y = static_cast<float>(m_h - 2);
        const float a = height_intersect / (intersect_y * intersect_y);
        return 2 * a * from_bottom;
    }
    float max_height() const
    {
        if (m_pagoda) return static_cast<float>(m_h - (m_overhang + 2)) * m_slope + pagoda_slope_at(0) + pagoda_slope_at(1);
        return static_cast<float>(m_h - m_overhang) * m_slope;
    }
    float pagoda_corner(float x) const
    {
        const int corner = std::min(4, std::max(0, m_h - 4));
        if (x < static_cast<float>(corner) && m_l_end == EdgeEnd::Normal) {
            const float s = static_cast<float>(corner) - x;
            return s * s * (1 / 16.0f) * m_slope;
        }
        if (x > static_cast<float>(m_w - corner) && m_r_end == EdgeEnd::Normal) {
            const float s = x - static_cast<float>(m_w - corner);
            return s * s * (1 / 16.0f) * m_slope;
        }
        return 0;
    }

    float m_height, m_slope;
    V2 m_tl, m_xn, m_yn;
    float m_b = 0, m_r = 0, m_t = 0, m_l = 0; // the quad's extent along its axes
    EdgeEnd m_l_end, m_r_end;
    int m_top_overhang;
    bool m_pagoda;
    float m_tile_size = kTileSize;
    int m_overhang = 1;
    int m_w = 0, m_h = 0;
    std::vector<Tile> m_tiles;
};

struct RoofShape {
    RoofEntry entry;
    std::vector<RoofEdge> edges;

    float height_at(float x, float y) const
    {
        for (const RoofEdge& e : edges) {
            const float h = e.height_at(x, y);
            if (h != kInf) return h;
        }
        return kInf;
    }
};

// The band down a roof's open edge: trim on top, the shingles' cut side
// below. The renderer draws these one-sided (the two ridge bands lie back to
// back), so each band faces away from the tile it closes, `inside`.
void draw_trim(LotMesh& trim, LotMesh& edges, V3 from, V3 to, V3 inside)
{
    static const float uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    const V3 along = to - from, mid = (from + to) * 0.5f - inside;
    // (to - from) x down is the band's normal for the winding below.
    const bool flip = along.y * mid.x - along.x * mid.y > 0;
    auto quad = [&](LotMesh& m, const V3 (&q)[4]) {
        if (flip) {
            add_triangle(m, q[0], q[2], q[1], uv[0], uv[2], uv[1]);
            add_triangle(m, q[2], q[0], q[3], uv[2], uv[0], uv[3]);
        } else {
            add_triangle(m, q[0], q[1], q[2], uv[0], uv[1], uv[2]);
            add_triangle(m, q[2], q[3], q[0], uv[2], uv[3], uv[0]);
        }
    };
    const V3 v[4] = {from, to, to + V3{0, 0, -kThicknessTop}, from + V3{0, 0, -kThicknessTop}};
    quad(trim, v);
    const V3 e[4] = {v[3], v[2], v[2] + V3{0, 0, -kThicknessInner}, v[3] + V3{0, 0, -kThicknessInner}};
    quad(edges, e);
}

void RoofEdge::build(LotMesh& top, LotMesh& edges, LotMesh& trim, LotMesh& under) const
{
    V3 base{m_tl.x, m_tl.y, m_height + max_height() + kThicknessTop};
    const V3 x_tile{m_xn.x * m_tile_size, m_xn.y * m_tile_size, 0};
    V3 y_tile{m_yn.x * -m_tile_size, m_yn.y * -m_tile_size, -m_slope};
    if (m_l_end != EdgeEnd::FlatShort) base = base - x_tile * static_cast<float>(m_overhang);

    static const float under_uv[5][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}, {0.5f, 0.5f}};
    float y_base = 0;
    for (int y = 0; y < m_h; ++y) {
        if (m_pagoda) y_tile.z = -pagoda_slope_at(y);
        for (int x = 0; x < m_w; ++x) {
            const Tile& t = m_tiles[static_cast<size_t>(y * m_w + x)];
            const AtlasIndex graphic = t.atlas();
            if (graphic.index == -1) continue;

            V3 v[5];
            v[0] = base + x_tile * static_cast<float>(x) + V3{y_tile.x, y_tile.y, 0} * static_cast<float>(y);
            v[0].z += y_base;
            v[1] = v[0] + x_tile;
            v[2] = v[1] + y_tile;
            v[3] = v[0] + y_tile;
            if (m_pagoda) {
                v[0].z += pagoda_corner(static_cast<float>(x));
                v[1].z += pagoda_corner(static_cast<float>(x + 1));
                v[2].z += pagoda_corner(static_cast<float>(x + 1));
                v[3].z += pagoda_corner(static_cast<float>(x));
            }
            v[4] = (v[0] + v[1] + v[2] + v[3]) * 0.25f;

            const float bu = static_cast<float>(graphic.index % 5) * kAtlasCell;
            const float bv = 1 - (static_cast<float>(graphic.index / 5) * kAtlasCell + kAtlasYOffset);
            float uv[5][2] = {
                {bu, bv - kAtlasCell}, {bu + kAtlasCell, bv - kAtlasCell}, {bu + kAtlasCell, bv}, {bu, bv},
                {bu + kAtlasCell / 2, bv - kAtlasCell / 2},
            };
            if (graphic.flip) {
                std::swap(uv[0], uv[1]);
                std::swap(uv[2], uv[3]);
            }
            V3 u[5];
            for (int k = 0; k < 5; ++k) u[k] = v[k] + V3{0, 0, -kThicknessTotal};

            auto tri = [&](int a, int b, int c) {
                add_triangle(top, v[a], v[b], v[c], uv[a], uv[b], uv[c]);
                add_triangle(under, u[b], u[a], u[c], under_uv[b], under_uv[a], under_uv[c]);
            };
            const uint8_t cut = t.cut;
            if (cut == 0) {
                tri(0, 1, 2);
                tri(2, 3, 0);
            } else {
                if (!(cut & CutTop)) tri(0, 1, 4);
                if (!(cut & CutRight)) tri(1, 2, 4);
                if (!(cut & CutBottom)) tri(2, 3, 4);
                if (!(cut & CutLeft)) tri(3, 0, 4);
            }
            if (y == 0 && !(cut & CutTop)) draw_trim(trim, edges, v[1], v[0], v[4]);
            if (y == m_h - 1 && !(cut & CutBottom)) draw_trim(trim, edges, v[3], v[2], v[4]);
            if (m_l_end != EdgeEnd::Normal && x == 0 && !(cut & CutLeft)) draw_trim(trim, edges, v[0], v[3], v[4]);
            if (m_r_end != EdgeEnd::Normal && x == m_w - 1 && !(cut & CutRight)) draw_trim(trim, edges, v[2], v[1], v[4]);
        }
        y_base += y_tile.z;
    }
}

void RoofEdge::remove_tiles_under(const RoofShape& other)
{
    // Used where tiles can't be matched up (different slopes or shapes): a
    // tile goes only when all four corners are under the other roof.
    V3 base{m_tl.x, m_tl.y, m_height + static_cast<float>(m_h - 1) * m_slope};
    const V3 x_tile{m_xn.x * m_tile_size, m_xn.y * m_tile_size, 0};
    const V3 y_tile{m_yn.x * -m_tile_size, m_yn.y * -m_tile_size, -m_slope};
    base = base - x_tile;
    auto below = [&](const V3& p) {
        const float h = other.height_at(p.x, p.y);
        return h != kInf && p.z + kBias < h;
    };
    for (int y = 0; y < m_h; ++y) {
        for (int x = 0; x < m_w; ++x) {
            const V3 tl = base + x_tile * static_cast<float>(x) + y_tile * static_cast<float>(y);
            const V3 tr = tl + x_tile, br = tr + y_tile, bl = tl + y_tile;
            if (below(tl) && below(tr) && below(br) && below(bl)) tile(x, y)->remove();
        }
    }
}

bool RoofEdge::intersect(RoofEdge& other)
{
    // Only possible when both grids line up.
    const float height_offset = m_height / m_slope - other.m_height / other.m_slope;
    if (m_slope != other.m_slope || std::abs(height_offset - std::nearbyint(height_offset)) > kBias || m_tile_size != other.m_tile_size ||
        m_pagoda || other.m_pagoda) {
        return false;
    }
    float angle = std::acos(std::clamp(dot(m_xn, other.m_xn), -1.0f, 1.0f)) * 180.0f / 3.14159265358979f;
    if (dot(m_xn, other.m_yn) < 0) angle = -angle;
    const float notches = angle / 90;
    if (std::abs(std::nearbyint(notches) - notches) > kBias) return false;
    const int dir_diff = (static_cast<int>(std::nearbyint(notches)) + 4) % 4;

    int xto = round_even(dot(m_xn, other.m_tl - m_tl) / m_tile_size);
    int yto = round_even(dot(m_yn, other.m_tl - m_tl) / m_tile_size);

    switch (dir_diff) {
    case 0: {
        // Parallel: the higher roof's tiles win; at the same height, keep the
        // tile that best shows both.
        xto += left_extra() - other.left_extra();
        const int height_offset_tiles = yto + (m_h - other.m_h);
        const float height_diff = (m_height - other.m_height) + static_cast<float>(height_offset_tiles) * m_slope;
        const int x_from = std::max(0, xto), x_to = std::min(m_w - 1, xto + other.m_w - 1);
        const int y_from = std::max(0, -yto), y_to = std::min(m_h - 1, (other.m_h - 1) - yto);
        const int x_from_o = std::max(0, -xto), y_from_o = std::max(0, yto);
        for (int y = y_from, yo = y_from_o; y <= y_to; ++y, ++yo) {
            for (int x = x_from, xo = x_from_o; x <= x_to; ++x, ++xo) {
                Tile* t = tile(x, y);
                Tile* ot = other.tile(xo, yo);
                if (!t || !ot) continue;
                if (std::abs(height_diff) < kBias) {
                    if (t->overlap_priority() > ot->overlap_priority()) {
                        t->add_joins_from(*ot);
                        ot->remove();
                    } else {
                        ot->add_joins_from(*t);
                        t->remove();
                    }
                } else if (height_diff > 0) {
                    if (!is_overhang(x, y) || (m_height == other.m_height && other.is_overhang_x(xo))) other.cut_using(*t, xo, yo, 0);
                } else {
                    if (!other.is_overhang(xo, yo) || (m_height == other.m_height && is_overhang_x(x))) cut_using(*ot, x, y, 0);
                }
            }
        }
        break;
    }
    case 1:
    case 3: {
        // At right angles: the left edge sees the meeting line as "/", the right as "\".
        if (dir_diff == 3) std::tie(xto, yto) = std::pair{-yto, xto};
        RoofEdge& left = dir_diff == 3 ? other : *this;
        RoofEdge& right = dir_diff == 3 ? *this : other;
        xto += left.left_extra();
        yto += right.left_extra();
        const int x_from = std::max(0, xto - right.m_h), x_to = std::min(left.m_w - 1, xto - 1);
        const int y_from = std::max(0, -yto), y_to = std::min(left.m_h - 1, (right.m_w - 1) - yto);
        const int x_from_o = std::max(0, yto), y_from_o = std::min(right.m_h - 1, xto - 1);
        const int notches_l = round_even(left.m_height / left.m_slope);
        const int notches_r = round_even(right.m_height / right.m_slope);
        for (int y = y_from, xo = x_from_o; y <= y_to; ++y, ++xo) {
            for (int x = x_from, yo = y_from_o; x <= x_to; ++x, --yo) {
                Tile* t = left.tile(x, y);
                Tile* ot = right.tile(xo, yo);
                if (!t || !ot) continue;
                const int h = notches_l + (left.m_h - 1) - y;
                const int ho = notches_r + (right.m_h - 1) - yo;
                if (h < ho) {
                    if (!right.is_overhang(xo, yo)) left.cut_using(*ot, x, y, 3);
                } else if (h == ho) {
                    // Both at the same height: a valley or a hip line.
                    if (left.is_overhang(x, y) == right.is_overhang(xo, yo)) {
                        ot->cut_with(static_cast<uint8_t>((t->cut & CutTopLeft) | CutBottomRight), 1);
                        t->cut_with(static_cast<uint8_t>((ot->cut & CutTopRight) | CutBottomLeft), 3);
                    }
                    if ((ot->cut & CutTopRight) != CutTopRight) {
                        t->add_join(TileJoin::Left);
                        if (y > 0) {
                            left.tile(x, y - 1)->add_join(TileJoin::SmallLeft);
                            if (x < left.m_w - 1) left.tile(x + 1, y - 1)->add_join(TileJoin::SmallRight);
                        }
                        if (x > 0 && y == y_to) left.tile(x - 1, y)->add_join(TileJoin::SmallLeft);
                    }
                    if ((t->cut & CutTopLeft) != CutTopLeft) {
                        ot->add_join(TileJoin::Right);
                        if (yo > 0) {
                            right.tile(xo, yo - 1)->add_join(TileJoin::SmallRight);
                            if (xo > 0) right.tile(xo - 1, yo - 1)->add_join(TileJoin::SmallLeft);
                        }
                        if (xo < right.m_w - 1) right.tile(xo + 1, yo)->add_join(TileJoin::SmallRight);
                    }
                } else if (!left.is_overhang(x, y)) {
                    right.cut_using(*t, xo, yo, 1);
                }
            }
        }
        break;
    }
    case 2: {
        // Facing each other: the lower tiles go, and the meeting line gets a ridge.
        xto += left_extra() + other.right_extra();
        const int x_from = std::max(0, xto - other.m_w), x_to = std::min(m_w - 1, xto - 1);
        const int y_from = std::max(0, -yto - other.m_h), y_to = std::min(m_h - 1, -yto - 1);
        const int x_from_o = std::min(other.m_w - 1, xto - 1), y_from_o = std::min(other.m_h - 1, -yto - 1);
        const int notches = round_even(m_height / m_slope);
        const int notches_o = round_even(other.m_height / other.m_slope);
        for (int y = y_from, yo = y_from_o; y <= y_to; ++y, --yo) {
            const int h = notches + (m_h - 1) - y;
            const int ho = notches_o + (other.m_h - 1) - yo;
            for (int x = x_from, xo = x_from_o; x <= x_to; ++x, --xo) {
                Tile* t = tile(x, y);
                Tile* ot = other.tile(xo, yo);
                if (!t || !ot) continue;
                if (h < ho) {
                    if (!other.is_overhang(xo, yo) || (m_height == other.m_height && is_overhang_x(x))) cut_using(*ot, x, y, 2);
                    if (ho == h + 1 && !(base_cut(t->base) & CutTop) && y > 0) {
                        if (Tile* n = other.tile(xo - 1, yo)) n->add_join(TileJoin::SmallLeft);
                        ot->add_join(TileJoin::Bottom);
                        if (Tile* n = other.tile(xo + 1, yo)) n->add_join(TileJoin::SmallRight);
                    }
                } else {
                    if (!is_overhang(x, y) || (m_height == other.m_height && other.is_overhang_x(xo))) other.cut_using(*t, xo, yo, 2);
                    if (h == ho + 1 && !(base_cut(ot->base) & CutTop) && yo > 0) {
                        if (Tile* n = tile(x - 1, y)) n->add_join(TileJoin::SmallLeft);
                        t->add_join(TileJoin::Bottom);
                        if (Tile* n = tile(x + 1, y)) n->add_join(TileJoin::SmallRight);
                    }
                }
            }
        }
        break;
    }
    }
    return true;
}

// ---- Roof shapes ----

V2 diagonal_vector(const RoofEntry& e)
{
    // The rectangle's sides in the diagonal basis (1, 1) and (-1, 1).
    const V2 v{e.x_to - e.x_from, e.y_to - e.y_from};
    const float yd = (v.y - v.x) / 2;
    return {v.y - yd, yd};
}
V2 from_diagonal(V2 d) { return {d.x - d.y, d.x + d.y}; }

int direction_of(V2 v)
{
    if (std::abs(v.y) > std::abs(v.x)) return v.x > 0 ? 0 : 2;
    return v.y > 0 ? 1 : 3;
}

V2 rotate(V2 v, int dir)
{
    switch (dir) {
    case 1: return {-v.y, v.x};
    case 2: return {-v.x, -v.y};
    case 3: return {v.y, -v.x};
    default: return v;
    }
}

// The rectangle's corners, axis-aligned or on the diagonal grid.
struct Corners {
    V2 bl, br, tr, tl;
    V2 size; // in the rectangle's own axes
};

Corners corners_of(const RoofEntry& e, bool diagonal)
{
    Corners c;
    if (!diagonal) {
        c.bl = {std::min(e.x_from, e.x_to), std::min(e.y_from, e.y_to)};
        c.tr = {std::max(e.x_from, e.x_to), std::max(e.y_from, e.y_to)};
        c.br = {c.tr.x, c.bl.y};
        c.tl = {c.bl.x, c.tr.y};
        c.size = c.tr - c.bl;
        return c;
    }
    const V2 d = diagonal_vector(e);
    const V2 from{e.x_from, e.y_from};
    const float lx = std::min(0.0f, d.x), hx = std::max(0.0f, d.x), ly = std::min(0.0f, d.y), hy = std::max(0.0f, d.y);
    c.bl = from + from_diagonal({lx, ly});
    c.tr = from + from_diagonal({hx, hy});
    c.br = from + from_diagonal({hx, ly});
    c.tl = from + from_diagonal({lx, hy});
    c.size = {hx - lx, hy - ly};
    return c;
}

std::unique_ptr<RoofShape> make_roof(const RoofEntry& e, float h)
{
    auto roof = std::make_unique<RoofShape>();
    roof->entry = e;
    auto& edges = roof->edges;
    const float slope = e.angle;
    const EdgeEnd F = EdgeEnd::Flat, N = EdgeEnd::Normal, S = EdgeEnd::FlatShort;

    auto gable = [&](bool diagonal, bool is_long, bool pagoda) {
        const Corners c = corners_of(e, diagonal);
        const int dir = diagonal ? direction_of(diagonal_vector(e)) : direction_of({e.x_to - e.x_from, e.y_to - e.y_from});
        const auto axis = [&](V2 v) { return diagonal ? from_diagonal(v) : v; };
        if ((dir % 2) == (is_long ? 1 : 0)) {
            const V2 to_top = axis({0, c.size.y / 2});
            edges.emplace_back(h, slope, c.bl, c.br, c.br + to_top, c.bl + to_top, F, F, 0, pagoda);
            edges.emplace_back(h, slope, c.tr, c.tl, c.tl - to_top, c.tr - to_top, F, F, 0, pagoda);
        } else {
            const V2 to_top = axis({c.size.x / 2, 0});
            edges.emplace_back(h, slope, c.br, c.tr, c.tr - to_top, c.br - to_top, F, F, 0, pagoda);
            edges.emplace_back(h, slope, c.tl, c.bl, c.bl + to_top, c.tl + to_top, F, F, 0, pagoda);
        }
    };
    auto hip = [&](bool diagonal, bool pagoda, float max_inset) {
        const Corners c = corners_of(e, diagonal);
        const float m = std::min(max_inset, std::min(c.size.x, c.size.y) / 2);
        const V2 mx = diagonal ? from_diagonal({m, 0}) : V2{m, 0};
        const V2 my = diagonal ? from_diagonal({0, m}) : V2{0, m};
        edges.emplace_back(h, slope, c.bl, c.br, c.br + my, c.bl + my, N, N, 0, pagoda);
        edges.emplace_back(h, slope, c.br, c.tr, c.tr - mx, c.br - mx, N, N, 0, pagoda);
        edges.emplace_back(h, slope, c.tr, c.tl, c.tl - my, c.tr - my, N, N, 0, pagoda);
        edges.emplace_back(h, slope, c.tl, c.bl, c.bl + mx, c.tl + mx, N, N, 0, pagoda);
    };
    auto shed_gable = [&](bool diagonal, bool pagoda) {
        const Corners c = corners_of(e, diagonal);
        const int dir = diagonal ? direction_of(diagonal_vector(e)) : direction_of({e.x_to - e.x_from, e.y_to - e.y_from});
        // Diagonal sheds (not pagodas) reach half a tile past their high side.
        const V2 over = diagonal && !pagoda ? from_diagonal(rotate({0.5f, 0}, dir)) : V2{};
        const int top = diagonal ? 2 : 0;
        switch (dir) {
        case 0: edges.emplace_back(h, slope, c.tl, c.bl, c.br + over, c.tr + over, F, F, top, pagoda); break;
        case 1: edges.emplace_back(h, slope, c.bl, c.br, c.tr + over, c.tl + over, F, F, top, pagoda); break;
        case 2: edges.emplace_back(h, slope, c.br, c.tr, c.tl + over, c.bl + over, F, F, top, pagoda); break;
        default: edges.emplace_back(h, slope, c.tr, c.tl, c.bl + over, c.br + over, F, F, top, pagoda); break;
        }
    };
    auto shed_hip = [&](bool diagonal) {
        const Corners c = corners_of(e, diagonal);
        const int dir = diagonal ? direction_of(diagonal_vector(e)) : direction_of({e.x_to - e.x_from, e.y_to - e.y_from});
        const V2 corners[4] = {c.tl, c.bl, c.br, c.tr};
        const float m = (dir % 2) == 0 ? std::min(c.size.x, c.size.y / 2) : std::min(c.size.x / 2, c.size.y);
        const auto axis = [&](V2 v) { return diagonal ? from_diagonal(v) : v; };
        V2 towards = axis(rotate({m, 0}, dir));
        const V2 to_top = axis(rotate({0, m}, dir));
        const V2 c1 = corners[dir], c2 = corners[(dir + 1) % 4], c3 = corners[(dir + 2) % 4], c4 = corners[(dir + 3) % 4];
        if (diagonal) towards = towards + from_diagonal(rotate({0.5f, 0}, dir));
        const EdgeEnd side = diagonal ? F : S;
        edges.emplace_back(h, slope, c4, c1, c1 - to_top, c4 - to_top, side, N);
        edges.emplace_back(h, slope, c1, c2, c2 + towards, c1 + towards, N, N, diagonal ? 2 : 0);
        edges.emplace_back(h, slope, c2, c3, c3 + to_top, c2 + to_top, N, side);
    };

    switch (e.type) {
    case RoofEntry::ShedGable: shed_gable(false, false); break;
    case RoofEntry::ShedHip: shed_hip(false); break;
    case RoofEntry::ShortGable: gable(false, false, false); break;
    case RoofEntry::LongGable: gable(false, true, false); break;
    case RoofEntry::Hip: hip(false, false, kInf); break;
    case RoofEntry::Mansard: hip(false, false, 3); break;
    case RoofEntry::DiagonalLongGable: gable(true, true, false); break;
    case RoofEntry::DiagonalShortGable: gable(true, false, false); break;
    case RoofEntry::DiagonalHip: hip(true, false, kInf); break;
    case RoofEntry::DiagonalShedGable: shed_gable(true, false); break;
    case RoofEntry::DiagonalShedHip: shed_hip(true); break;
    case RoofEntry::PagodaHip: hip(false, true, kInf); break;
    case RoofEntry::PagodaLongGable: gable(false, true, true); break;
    case RoofEntry::PagodaShedGable: shed_gable(false, true); break;
    case RoofEntry::DiagonalPagodaHip: hip(true, true, kInf); break;
    case RoofEntry::DiagonalPagodaLongGable: gable(true, true, true); break;
    case RoofEntry::DiagonalPagodaShedGable: shed_gable(true, true); break;
    default: return nullptr; // cones, domes, octagons and greenhouses aren't built yet
    }
    return roof;
}

} // namespace

struct RoofCollection::Roof : RoofShape {};

RoofCollection::RoofCollection(const std::vector<RoofEntry>& entries, const Array3D& elevation, int32_t base_floor)
{
    auto interp = [&](float x, float y, int32_t level) {
        if (elevation.depth == 0 || elevation.width == 0 || elevation.height == 0) return 0.0f;
        const int l = std::clamp(level - base_floor, 0, elevation.depth - 1);
        auto at = [&](int cx, int cy) {
            return elevation.f32(l, std::clamp(cx, 0, elevation.width - 1), std::clamp(cy, 0, elevation.height - 1));
        };
        const int ix = static_cast<int>(x), iy = static_cast<int>(y);
        const float fx = std::fmod(x, 1.0f), fy = std::fmod(y, 1.0f);
        const float a = at(ix, iy) + (at(ix + 1, iy) - at(ix, iy)) * fx;
        const float b = at(ix, iy + 1) + (at(ix + 1, iy + 1) - at(ix, iy + 1)) * fx;
        return a + (b - a) * fy;
    };
    uint32_t style = 0;
    for (const RoofEntry& e : entries) {
        style = e.pattern;
        auto shape = make_roof(e, interp(e.x_from, e.y_from, e.level_from));
        if (!shape || shape->edges.empty()) continue;
        // Each new roof is cut against the ones already placed.
        for (auto& existing : m_roofs) {
            for (RoofEdge& edge : existing->edges) {
                for (RoofEdge& other : shape->edges) {
                    if (!edge.intersect(other)) {
                        edge.remove_tiles_under(*shape);
                        other.remove_tiles_under(*existing);
                    }
                }
            }
        }
        auto roof = std::make_unique<Roof>();
        static_cast<RoofShape&>(*roof) = std::move(*shape);
        m_roofs.push_back(std::move(roof));
    }
    if (style != 0) m_style = style;
}

RoofCollection::~RoofCollection() = default;
RoofCollection::RoofCollection(RoofCollection&&) noexcept = default;
RoofCollection& RoofCollection::operator=(RoofCollection&&) noexcept = default;

size_t RoofCollection::size() const { return m_roofs.size(); }

float RoofCollection::height_at(float x, float y, int32_t level, float fallback, float offset) const
{
    float best = -kInf;
    for (const auto& roof : m_roofs) {
        if (roof->entry.level_from != level) continue;
        const float h = roof->height_at(x, y);
        if (h != kInf && h > best) best = h;
    }
    return best == -kInf ? fallback : best - offset;
}

void RoofCollection::build(LotMesh& top, LotMesh& edges, LotMesh& trim, LotMesh& under) const
{
    for (const auto& roof : m_roofs) {
        for (const RoofEdge& edge : roof->edges) edge.build(top, edges, trim, under);
    }
}

std::unordered_map<uint32_t, RoofStyle> load_roof_styles(const ResourceIndex& index, size_t& failures)
{
    std::unordered_map<uint32_t, RoofStyle> out;
    failures = 0;
    for (const ResourceKey& key : index.keys_of_type(type_ids::CatalogRoof)) {
        std::string error;
        auto data = index.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        const auto guid = props ? props->get_u32("guid") : std::nullopt;
        const std::string* top = props ? props->get("texturetop") : nullptr;
        if (!guid || !top) {
            ++failures;
            continue;
        }
        auto get = [&](const char* k) {
            const std::string* v = props->get(k);
            return v ? *v : *top;
        };
        out[*guid] = RoofStyle{*top, get("textureedges"), get("texturetrim"), get("textureunder")};
    }
    return out;
}

} // namespace genie
