#include "test_framework.h"

#include "app/camera_rig.h"
#include "app/lot_levels.h"
#include "content/lot_architecture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace genie;

namespace {

// A flat `size` x `size` lot with `levels` storeys 3 apart and one walled
// room from (1, 1) to (3, 3) on the ground, floored inside.
LotArchitecture room_lot(int size = 4, int levels = 2)
{
    LotArchitecture arch;
    auto& pat = arch.floor_patterns;
    pat.width = size, pat.height = size, pat.depth = levels, pat.element_size = 8;
    pat.data.assign(static_cast<size_t>(size) * size * levels * 8, 0);
    auto& el = arch.elevation;
    el.width = size + 1, el.height = size + 1, el.depth = levels, el.element_size = 4;
    el.data.assign(static_cast<size_t>(size + 1) * (size + 1) * levels * 4, 0);
    for (int l = 0; l < levels; ++l) {
        for (int x = 0; x <= size; ++x) {
            for (int y = 0; y <= size; ++y) {
                const float z = 3.0f * static_cast<float>(l);
                std::memcpy(el.data.data() + ((static_cast<size_t>(l) * (size + 1) + x) * (size + 1) + y) * 4, &z, 4);
            }
        }
    }
    for (int x = 1; x < 3; ++x) {
        for (int y = 1; y < 3; ++y) {
            for (int k = 0; k < 4; ++k) pat.data[((static_cast<size_t>(x) * size + y) * 8) + k * 2] = 1;
        }
    }
    arch.floor_map.entries = {{1, "tile"}};
    arch.wall_map.entries = {{1, "paper"}};
    arch.wall_layer.walls[7] = WallLayer::Entry{7, WallLayer::Normal, 1, 1};
    arch.wall_graph.positions = {{1, 1, 1, 0}, {2, 3, 1, 0}, {3, 3, 3, 0}, {4, 1, 3, 0}};
    // y = 1, x = 3, y = 3, x = 1
    arch.wall_graph.lines = {{7, 1, 0, 2, 0}, {7, 2, 0, 3, 0}, {7, 3, 0, 4, 0}, {7, 4, 0, 1, 0}};
    return arch;
}

float highest(const std::vector<LotMesh>& meshes)
{
    float top = -1;
    for (const auto& g : meshes) {
        for (size_t v = 0; v + 8 <= g.vertices.size(); v += 8) top = std::max(top, g.vertices[v + 2]);
    }
    return top;
}

} // namespace

TEST_CASE("walls can be built lowered, or left out, line by line")
{
    const LotArchitecture arch = room_lot();
    auto name = [](const std::string& v) { return v; };
    CHECK(highest(build_walls(arch, name)) == kWallHeight);
    const WallHeights stub{kWallStubHeight, kWallStubHeight};
    CHECK(std::abs(highest(build_walls(arch, name, {}, nullptr, [&](size_t) { return stub; })) - kWallStubHeight) < 1e-5f);
    CHECK(build_walls(arch, name, {}, nullptr, [](size_t) { return WallHeights{0, 0}; }).empty());
    // One wall whole, the rest lowered: the whole one still reaches full height.
    CHECK(highest(build_walls(arch, name, {}, nullptr, [&](size_t l) { return l == 0 ? WallHeights{} : stub; })) == kWallHeight);
    // A sloping wall: its top runs from one height to the other.
    const auto slope = build_walls(arch, name, {}, nullptr, [](size_t l) { return l == 0 ? WallHeights{0.5f, 2.0f} : WallHeights{0, 0}; });
    CHECK(std::abs(highest(slope) - 2.0f) < 1e-5f);
    // A door through a lowered wall leaves a gap in its top, and a door
    // through a sloping one is still cut.
    WallOpening door;
    door.a[0] = 1.5f, door.a[1] = 1, door.b[0] = 2.5f, door.b[1] = 1, door.z0 = 0, door.z1 = 2.2f;
    std::vector<bool> cut;
    auto top_tris = [](const std::vector<LotMesh>& meshes) {
        size_t n = 0;
        for (const auto& g : meshes) n += g.material == kWallTopMaterial ? g.indices.size() / 3 : 0;
        return n;
    };
    const auto lowered_door = build_walls(arch, name, {door}, &cut, [&](size_t l) { return l == 0 ? stub : WallHeights{0, 0}; });
    CHECK(cut.size() == 1 && cut[0]);
    CHECK(top_tris(lowered_door) == 4); // two pieces of top either side of the doorway
    build_walls(arch, name, {door}, &cut, [](size_t l) { return l == 0 ? WallHeights{0.5f, 3.0f} : WallHeights{0, 0}; });
    CHECK(cut[0]);
    // Floors one level at a time.
    CHECK(!build_floors(arch, name, 0).empty());
    CHECK(build_floors(arch, name, 1).empty());
}

TEST_CASE("cutaway lowers the walls facing the camera that have a room behind them")
{
    const LotArchitecture arch = room_lot();
    // Camera mostly off +y, a little toward +x: only the y = 3 wall faces it;
    // the side walls are turned more than 45 degrees away and stay up.
    std::vector<bool> cut = cutaway_walls(arch, 0.38f, 0.92f);
    CHECK(cut.size() == 4);
    CHECK(!cut[0] && !cut[1] && cut[2] && !cut[3]);
    // Mostly off +x: the x = 3 wall.
    cut = cutaway_walls(arch, 0.92f, 0.38f);
    CHECK(!cut[0] && cut[1] && !cut[2] && !cut[3]);
    // From a diagonal, both walls facing it.
    cut = cutaway_walls(arch, 0.7071f, 0.7071f);
    CHECK(!cut[0] && cut[1] && cut[2] && !cut[3]);
    // From the other side, the walls across the room.
    cut = cutaway_walls(arch, -0.38f, -0.92f);
    CHECK(cut[0] && !cut[1] && !cut[2] && !cut[3]);
    CHECK(top_built_level(arch) == 0);
    CHECK(wall_line_level(arch, 2) == 0);
    CHECK(is_lowerable_wall(arch, 0));
    // A door on the x = 3 wall.
    WallOpening door;
    door.a[0] = 3, door.a[1] = 1.5f, door.b[0] = 3, door.b[1] = 2.5f, door.z0 = 0, door.z1 = 2.2f;
    CHECK(wall_line_of(arch, door) == 1);
    float t = 0;
    CHECK(wall_line_through(arch, 3, 2.5f, 1.0f, t) == 1 && std::abs(t - 0.75f) < 1e-4f);
}

TEST_CASE("cutaway leaves up a far wall with only an open porch behind it")
{
    LotArchitecture arch = room_lot(6);
    // A floored porch past the y = 3 wall, open to the yard.
    for (int x = 1; x < 3; ++x) {
        for (int y = 3; y < 5; ++y) {
            for (int k = 0; k < 4; ++k) arch.floor_patterns.data[((static_cast<size_t>(x) * 6 + y) * 8) + k * 2] = 1;
        }
    }
    // Camera off -y, looking toward the porch.
    const std::vector<bool> cut = cutaway_walls(arch, 0.38f, -0.92f);
    CHECK(cut[0] && !cut[1] && !cut[2] && !cut[3]);
}

TEST_CASE("cutaway lowers every inside wall, whichever way it runs")
{
    LotArchitecture arch = room_lot();
    // An inside wall down the middle of the room, x = 2: line 4.
    arch.wall_graph.positions.push_back({5, 2, 1, 0});
    arch.wall_graph.positions.push_back({6, 2, 3, 0});
    arch.wall_graph.lines.push_back({7, 5, 0, 6, 0});
    // Looking straight along it from +y: it goes, with the front wall.
    std::vector<bool> cut = cutaway_walls(arch, 0.0f, 1.0f);
    CHECK(!cut[0] && !cut[1] && cut[2] && !cut[3] && cut[4]);
    // From any other side too, while the outside walls follow the view.
    cut = cutaway_walls(arch, 0.38f, 0.92f);
    CHECK(cut[2] && cut[4]);
    cut = cutaway_walls(arch, -0.92f, 0.38f);
    CHECK(cut[3] && !cut[1] && cut[4]);
}

TEST_CASE("a window finds the house wall, not the foundation under it")
{
    LotArchitecture arch = room_lot();
    // A foundation side on the same line, listed first.
    arch.wall_layer.walls[9] = WallLayer::Entry{9, WallLayer::Foundation, 1, 1};
    arch.wall_graph.positions.push_back({11, 3, 1, 0});
    arch.wall_graph.positions.push_back({12, 3, 3, 0});
    arch.wall_graph.lines.insert(arch.wall_graph.lines.begin(), WallGraph::Line{9, 11, 0, 12, 0});
    float t = 0;
    CHECK(wall_line_through(arch, 3, 2, 1.0f, t) == 2);
}

TEST_CASE("cutaway walls rise to full height at the corners where they meet a wall that stays up")
{
    // A 3 x 3 room from (1, 1) to (4, 4), walled one tile at a time.
    LotArchitecture arch = room_lot(6);
    arch.wall_graph.positions.clear();
    arch.wall_graph.lines.clear();
    int32_t id = 1;
    auto corner = [&](float x, float y) {
        arch.wall_graph.positions.push_back({id, x, y, 0});
        return id++;
    };
    auto wall = [&](int32_t a, int32_t b) { arch.wall_graph.lines.push_back({7, a, 0, b, 0}); };
    // Front (y = 4), left to right: lines 0, 1, 2.
    std::vector<int32_t> front{corner(1, 4), corner(2, 4), corner(3, 4), corner(4, 4)};
    for (int k = 0; k < 3; ++k) wall(front[k], front[k + 1]);
    // Sides from the front corners back to y = 1: lines 3-5 (x = 1) and 6-8 (x = 4).
    std::vector<int32_t> left{front[0], corner(1, 3), corner(1, 2), corner(1, 1)};
    for (int k = 0; k < 3; ++k) wall(left[k], left[k + 1]);
    std::vector<int32_t> right{front[3], corner(4, 3), corner(4, 2), corner(4, 1)};
    for (int k = 0; k < 3; ++k) wall(right[k], right[k + 1]);
    wall(left[3], right[3]); // the back, line 9
    for (int x = 1; x < 4; ++x) {
        for (int y = 1; y < 4; ++y) {
            for (int k = 0; k < 4; ++k) arch.floor_patterns.data[((static_cast<size_t>(x) * 6 + y) * 8) + k * 2] = 1;
        }
    }
    const auto h = cutaway_heights(arch, 0.38f, 0.92f);
    CHECK(h.size() == 10);
    // Full height at both corners, down to the stub kCutawayRamp along.
    const float one = kWallHeight - (kWallHeight - kWallStubHeight) / kCutawayRamp;
    CHECK(std::abs(h[0].from - kWallHeight) < 1e-4f && std::abs(h[0].to - one) < 1e-4f);
    CHECK(std::abs(h[1].from - one) < 1e-4f && std::abs(h[1].to - one) < 1e-4f);
    CHECK(std::abs(h[2].from - one) < 1e-4f && std::abs(h[2].to - kWallHeight) < 1e-4f);
    // The side walls stay whole.
    for (size_t i = 3; i < 10; ++i) CHECK(h[i].whole());
    // Walls down lowers every whole wall.
    for (const WallHeights& d : walls_down_heights(arch)) CHECK((d == WallHeights{kWallStubHeight, kWallStubHeight}));
}

TEST_CASE("cutaway walls meeting an inside wall stay down, with no wedge")
{
    // A 3 x 3 room from (1, 1) to (4, 4), walled one tile at a time.
    LotArchitecture arch = room_lot(6);
    arch.wall_graph.positions.clear();
    arch.wall_graph.lines.clear();
    int32_t id = 1;
    auto corner = [&](float x, float y) {
        arch.wall_graph.positions.push_back({id, x, y, 0});
        return id++;
    };
    auto wall = [&](int32_t a, int32_t b) { arch.wall_graph.lines.push_back({7, a, 0, b, 0}); };
    // Front (y = 4), left to right: lines 0, 1, 2.
    std::vector<int32_t> front{corner(1, 4), corner(2, 4), corner(3, 4), corner(4, 4)};
    for (int k = 0; k < 3; ++k) wall(front[k], front[k + 1]);
    // Sides from the front corners back to y = 1: lines 3-5 (x = 1) and 6-8 (x = 4).
    std::vector<int32_t> left{front[0], corner(1, 3), corner(1, 2), corner(1, 1)};
    for (int k = 0; k < 3; ++k) wall(left[k], left[k + 1]);
    std::vector<int32_t> right{front[3], corner(4, 3), corner(4, 2), corner(4, 1)};
    for (int k = 0; k < 3; ++k) wall(right[k], right[k + 1]);
    wall(left[3], right[3]); // the back, line 9
    for (int x = 1; x < 4; ++x) {
        for (int y = 1; y < 4; ++y) {
            for (int k = 0; k < 4; ++k) arch.floor_patterns.data[((static_cast<size_t>(x) * 6 + y) * 8) + k * 2] = 1;
        }
    }
    for (int y = 1; y < 4; ++y) {
        for (int k = 0; k < 4; ++k) arch.floor_patterns.data[((static_cast<size_t>(4) * 6 + y) * 8) + k * 2] = 1;
    }
    const auto h = cutaway_heights(arch, 0.38f, 0.92f);
    CHECK(h.size() == 10);
    // A wedge at the outside corner (x = 1) only.
    CHECK(std::abs(h[0].from - kWallHeight) < 1e-4f);
    CHECK(std::abs(h[2].from - kWallStubHeight) < 1e-4f && std::abs(h[2].to - kWallStubHeight) < 1e-4f);
    const auto sides = indoor_sides(arch);
    CHECK(is_exterior_wall(sides, 3) && !is_exterior_wall(sides, 6));
}

TEST_CASE("a lot view shows the floors up to the one looked at, with its walls as the mode says")
{
    LotLevels levels;
    levels.ground = 0;
    levels.top = 1;
    levels.floor_height = {0, 3};
    using P = LotLevels::Piece;
    levels.pieces = {{1, 0, 0, P::Floor, 0, {}}, {2, 1, 0, P::WallsUp, 0, {}}, {3, 2, 0, P::WallsDown, 0, {}}, {4, 3, 0, P::WallsCut, 0, {}},
        {5, 4, 0, P::WallsCut, 1, {}}, {6, 5, 1, P::Floor, 0, {}}, {7, 6, 1, P::WallsUp, 0, {}}, {8, 7, 2, P::Roof, 0, {}}};
    // Two objects: a chair upstairs and a window in wall line 0 downstairs.
    levels.content_level = {-1, -1, -1, -1, -1, -1, -1, -1, 1, 0};
    levels.content_spots.assign(10, {});
    levels.content_spots[9] = {{0, 0.5f, 2.0f}};
    levels.line_level = {0};
    levels.down = {WallHeights{kWallStubHeight, kWallStubHeight}};
    for (auto& d : levels.cutaway) d = {WallHeights{}};
    levels.cutaway[0] = {WallHeights{kWallStubHeight, kWallStubHeight}};
    // Direction 1 slopes the wall: tall enough at the window only at its far end.
    levels.cutaway[2] = {WallHeights{0.5f, 3.0f}};
    std::vector<gfx::ModelInstance> contents(10);
    auto visible = [&] {
        std::vector<int> out;
        for (size_t i = 0; i < contents.size(); ++i) {
            if (contents[i].visible) out.push_back(static_cast<int>(i));
        }
        return out;
    };
    levels.apply(contents, 0, WallMode::Cutaway, 0);
    CHECK((visible() == std::vector<int>{0, 3}));
    levels.apply(contents, 0, WallMode::Cutaway, 1);
    CHECK((visible() == std::vector<int>{0, 4, 9}));
    levels.apply(contents, 0, WallMode::Down, 1);
    CHECK((visible() == std::vector<int>{0, 2}));
    levels.apply(contents, 0, WallMode::Up, 0);
    CHECK((visible() == std::vector<int>{0, 1, 9}));
    // Upstairs: the floor below keeps its walls up; the roof shows only in roof mode.
    levels.apply(contents, 1, WallMode::Up, 0);
    CHECK((visible() == std::vector<int>{0, 1, 5, 6, 8, 9}));
    levels.apply(contents, 1, WallMode::Roof, 0);
    CHECK((visible() == std::vector<int>{0, 1, 5, 6, 7, 8, 9}));
    levels.apply(contents, 0, WallMode::Cutaway, 2);
    CHECK((visible() == std::vector<int>{0}));
    CHECK(LotLevels::direction_of(1, 0.1f) == 0 && LotLevels::direction_of(1, 1) == 2 && LotLevels::direction_of(-0.1f, 1) == 4 &&
        LotLevels::direction_of(1, -1) == 14 && LotLevels::direction_of(-1, -0.1f) == 8);
}

TEST_CASE("the camera glides to where it's sent instead of jumping")
{
    CameraRig rig;
    CameraRig::Limits limits;
    limits.min_distance = 10, limits.max_distance = 1000;
    rig.set_limits(limits);
    gfx::OrbitCamera start;
    start.target = {0, 0, 0};
    start.distance = 100;
    rig.snap(start);
    CameraRig::Drive none;

    // Zooming eases in and stops at the limit.
    rig.zoom(100);
    rig.update(1.0f / 60, none);
    CHECK(rig.camera().distance < 100 && rig.camera().distance > 10);
    for (int i = 0; i < 300; ++i) rig.update(1.0f / 60, none);
    CHECK(std::abs(rig.camera().distance - 10) < 0.1f);
    CHECK(!rig.moving());
    // Zoomed in, the camera looks across the ground; zoomed out, down on it.
    const float near_pitch = rig.camera().pitch;
    rig.zoom(-100);
    for (int i = 0; i < 300; ++i) rig.update(1.0f / 60, none);
    CHECK(rig.camera().pitch > near_pitch + 0.3f);

    // Quarter turns settle on the diagonals.
    rig.rotate_quarter(1);
    for (int i = 0; i < 300; ++i) rig.update(1.0f / 60, none);
    const float q = 1.5707963f;
    CHECK(std::abs(std::remainder(rig.camera().yaw - q / 2, q)) < 1e-3f);

    // A held key speeds up gradually and the camera coasts to a stop after it's let go.
    CameraRig::Drive right;
    right.right = 1;
    const gfx::Vec3 before = rig.camera().target;
    rig.update(1.0f / 60, right);
    const gfx::Vec3 a = rig.goal().target;
    rig.update(1.0f / 60, right);
    const gfx::Vec3 b = rig.goal().target;
    const float first = std::hypot(a.x - before.x, a.z - before.z), second = std::hypot(b.x - a.x, b.z - a.z);
    CHECK(second > first);
    rig.update(1.0f / 60, none);
    const gfx::Vec3 c = rig.goal().target;
    CHECK(std::hypot(c.x - b.x, c.z - b.z) > 0);
    for (int i = 0; i < 600; ++i) rig.update(1.0f / 60, none);
    CHECK(!rig.moving());

    // A flicked drag keeps going a little after the button is let go.
    for (int i = 0; i < 5; ++i) {
        rig.update(1.0f / 60, none);
        rig.drag_pan(20, 0, 600);
    }
    rig.end_drag();
    const gfx::Vec3 released = rig.goal().target;
    rig.update(1.0f / 60, none);
    const gfx::Vec3 after = rig.goal().target;
    CHECK(std::hypot(after.x - released.x, after.z - released.z) > 0);
}

TEST_CASE("the camera stays over its bounds")
{
    CameraRig rig;
    CameraRig::Limits limits;
    limits.min_x = -10, limits.max_x = 10, limits.min_z = -10, limits.max_z = 10;
    rig.set_limits(limits);
    gfx::OrbitCamera start;
    start.distance = 50;
    rig.snap(start);
    rig.look_at({100, 0, -100});
    for (int i = 0; i < 300; ++i) rig.update(1.0f / 60, {});
    CHECK(std::abs(rig.camera().target.x - 10) < 1e-3f && std::abs(rig.camera().target.z + 10) < 1e-3f);
}

TEST_CASE("a camera shot glides from its start to its end, then hands back to the player")
{
    CameraRig rig;
    CameraRig::Limits limits;
    limits.min_distance = 6, limits.max_distance = 200;
    rig.set_limits(limits);
    gfx::OrbitCamera from, to;
    from.target = {0, 2, 0}, from.yaw = 6.0f, from.pitch = 0.6f, from.distance = 100;
    to.target = {10, 1, 20}, to.yaw = 0.2f, to.pitch = 0.1f, to.distance = 9;
    rig.play_shot(from, to, 4.0f);
    CHECK(rig.in_shot());
    const CameraRig::Drive none;
    CameraRig::Drive push;
    push.right = 1;
    rig.update(0.05f, push); // input is ignored during the shot
    CHECK(std::abs(rig.camera().distance - 100) < 1);
    for (int i = 0; i < 39; ++i) rig.update(0.05f, none);
    // Halfway: halfway along, and turned the short way round (6.0 to 0.2 + 2 pi).
    CHECK(std::abs(rig.camera().target.x - 5) < 0.01f);
    CHECK(std::abs(rig.camera().distance - 30) < 0.1f); // halfway on a log scale
    CHECK(rig.camera().yaw > 6.0f && rig.camera().yaw < 6.6f);
    for (int i = 0; i < 41; ++i) rig.update(0.05f, none);
    CHECK(!rig.in_shot());
    CHECK(std::abs(rig.camera().target.z - 20) < 0.01f && std::abs(rig.camera().distance - 9) < 0.01f);
    CHECK(std::abs(rig.camera().pitch - 0.1f) < 0.01f);
    // Ended early, it stays where it is.
    rig.play_shot(from, to, 4.0f);
    rig.update(0.1f, none);
    const float d = rig.camera().distance;
    rig.end_shot();
    rig.update(0.1f, none);
    CHECK(!rig.in_shot() && std::abs(rig.camera().distance - d) < 0.5f);
}
