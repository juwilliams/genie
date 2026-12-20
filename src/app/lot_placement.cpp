// Placing a new empty lot in the neighborhood.
//
// The Lots & Houses bin's Empty Lots page offers ten lot sizes. Picked, the
// lot rides under the mouse out over the neighborhood as a footprint of
// cells, green where it can go and red where it can't, snapped to the
// neighborhood's grid and turned to front the street it touches, as in the
// game. A click there holds it while the player names it; then it becomes a
// lot of the neighborhood, made from the game's own lot template for its
// size (TSData/Res/LotTemplates: its grass, mailbox and trash can, and the
// street in front, which lies on the neighborhood's street), that can be
// entered and built on, and that a family can move into. As the game does,
// the ground round it is brought level with it, and trees and other
// decorations on it go.
//
// Like a family moved in, a new lot is kept for the session (and for the
// neighborhood when it is opened again), not written to the neighborhood's files.

#include "app/neighborhood_view.h"

#include "content/lot_terrain.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace genie {

namespace {

constexpr float kCell = NeighborhoodTerrain::kGridSize;

// A flat square from (0, 0) to (w, h) in its own space, z up, with UVs of
// `uv_per_unit` a unit.
ModelMesh flat_square(float w, float h, float uv_per_unit)
{
    ModelMesh mesh;
    const float u = w * uv_per_unit, v = h * uv_per_unit;
    mesh.vertices = {0, 0, 0, 0, 0, 1, 0, 0, w, 0, 0, 0, 0, 1, u, 0, w, h, 0, 0, 0, 1, u, v, 0, h, 0, 0, 0, 1, 0, v};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    return mesh;
}

// The footprint as the game draws it while a lot is carried: its yard
// tinted (green where it can go, brown where it can't), the street it comes
// with sketched in its front row where there's no street yet, and a blue
// arrow over the front edge pointing to the street. `size_x` x `size_y`
// cells, `front` its front edge; pixel rows run along world y.
std::shared_ptr<const ModelImage> footprint_picture(int size_x, int size_y, int front, bool ok)
{
    constexpr int kPx = 32; // pixels a cell
    auto img = std::make_shared<ModelImage>();
    img->width = size_x * kPx;
    img->height = size_y * kPx;
    img->rgba.assign(static_cast<size_t>(img->width) * img->height * 4, 0);
    auto put = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || y < 0 || x >= img->width || y >= img->height) return;
        uint8_t* p = &img->rgba[(static_cast<size_t>(y) * img->width + x) * 4];
        p[0] = r, p[1] = g, p[2] = b, p[3] = a;
    };
    // Each pixel by where it is from the front: `back` across the lot away
    // from the street (0 at the front edge, in cells), `along` the street.
    const bool along_x = front == 0 || front == 2;
    const float width = static_cast<float>(along_x ? size_y : size_x);
    for (int y = 0; y < img->height; ++y) {
        for (int x = 0; x < img->width; ++x) {
            const float cx = (x + 0.5f) / kPx, cy = (y + 0.5f) / kPx;
            float back = 0, along = 0;
            switch (front) {
            case 0: back = cx, along = cy; break;
            case 1: back = size_y - cy, along = cx; break;
            case 2: back = size_x - cx, along = cy; break;
            default: back = cy, along = cx; break;
            }
            if (back >= 1) {
                // The yard.
                if (ok) put(x, y, 70, 150, 40, 120);
                else put(x, y, 130, 80, 25, 130);
            } else if (!ok) {
                // The street it would come with: its edges and a dashed middle.
                const float t = back;
                const bool edge = std::fabs(t - 0.2f) < 0.03f || std::fabs(t - 0.8f) < 0.03f;
                const bool dash = std::fabs(t - 0.5f) < 0.025f && std::fmod(along, 0.5f) < 0.25f;
                if (edge || dash) put(x, y, 225, 225, 225, 210);
            }
            // The arrow: across the yard's edge, pointing into the street.
            const float u = along - width / 2; // across the arrow
            const float v = back - 1;          // 0 at the yard's edge, below 0 in the street row
            const bool shaft = std::fabs(u) < 0.08f && v > -0.32f && v < 0.2f;
            const bool head = v >= -0.65f && v <= -0.3f && std::fabs(u) < 0.28f * (v + 0.65f) / 0.35f;
            if (shaft || head) put(x, y, 140, 175, 225, 235);
        }
    }
    return img;
}

} // namespace

void NeighborhoodView::index_lot_sites(const NeighborhoodTerrain& terrain, const std::vector<RoadDecoration>& roads)
{
    m_site_map = {};
    m_site_terrain = terrain;
    m_site_roads = roads;
    // The roads were just added (one model, the last); decorations come before the lots.
    m_roads_instance = roads.empty() || m_instances.empty() ? SIZE_MAX : m_instances.size() - 1;
    m_decorations_end = m_roads_instance == SIZE_MAX ? m_instances.size() : m_roads_instance;
    for (const LotRecord& lot : m_lots) m_decorations_end = std::min(m_decorations_end, lot.instance);
    m_site_map.cells_x = terrain.grid_w - 1;
    m_site_map.cells_y = terrain.grid_h - 1;
    m_site_map.heights = terrain.heights;
    m_site_map.sea_level = terrain.sea_level;
    for (const RoadDecoration& r : roads) {
        float x = 0, y = 0;
        for (const auto& c : r.corners) x += c[0] / 4, y += c[1] / 4;
        m_site_map.roads.insert({static_cast<int>(std::floor(x / kCell)), static_cast<int>(std::floor(y / kCell))});
    }
}

void NeighborhoodView::set_lot_placement(int a, int b)
{
    if (m_site_held) return; // waiting for its name
    const std::pair<int, int> size{a, b};
    if (size == m_placing_size && m_placing) return;
    m_placing_size = size;
    m_placing = empty_lot_shape(a, b);
    m_site_known = false;
    m_lot_ghost.clear();
    if (!m_placing) return;
    // The cells under the lots already there, but for their street: lots
    // across a street from each other share it.
    m_site_map.taken.clear();
    for (const LotRecord& lot : m_lots) {
        for (int x = static_cast<int>(std::lround(lot.x0 / kCell)); x < static_cast<int>(std::lround(lot.x1 / kCell)); ++x) {
            for (int y = static_cast<int>(std::lround(lot.y0 / kCell)); y < static_cast<int>(std::lround(lot.y1 / kCell)); ++y) {
                if (!m_site_map.roads.contains({x, y})) m_site_map.taken.insert({x, y});
            }
        }
    }
}

bool NeighborhoodView::ground_under(float nx, float ny, float& gx, float& gy) const
{
    if (m_site_map.heights.empty()) return false;
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Vec3 a = m_inverse_vp.project({cx, cy, -1});
    const gfx::Vec3 b = m_inverse_vp.project({cx, cy, 1});
    // The ground's height under a point (renderer space: x, height, game y).
    auto ground = [this](float x, float y) {
        const float fx = std::clamp(x / kCell, 0.0f, static_cast<float>(m_site_map.cells_x) - 0.001f);
        const float fy = std::clamp(y / kCell, 0.0f, static_cast<float>(m_site_map.cells_y) - 0.001f);
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
        const float tx = fx - ix, ty = fy - iy;
        const float h0 = m_site_map.height(ix, iy) * (1 - tx) + m_site_map.height(ix + 1, iy) * tx;
        const float h1 = m_site_map.height(ix, iy + 1) * (1 - tx) + m_site_map.height(ix + 1, iy + 1) * tx;
        return h0 * (1 - ty) + h1 * ty;
    };
    auto above = [&](float t) {
        const gfx::Vec3 p = a + (b - a) * t;
        return p.y > ground(p.x, p.z);
    };
    constexpr int kSteps = 600;
    float prev = 0;
    for (int i = 1; i <= kSteps; ++i) {
        const float t = static_cast<float>(i) / kSteps;
        if (above(t)) {
            prev = t;
            continue;
        }
        float lo = prev, hi = t;
        for (int k = 0; k < 20; ++k) {
            const float mid = (lo + hi) / 2;
            (above(mid) ? lo : hi) = mid;
        }
        const gfx::Vec3 p = a + (b - a) * hi;
        gx = p.x;
        gy = p.z;
        return true;
    }
    return false;
}

void NeighborhoodView::update_lot_site(float nx, float ny)
{
    m_site_mouse = {nx, ny};
    if (!m_placing || m_site_held || m_selected >= 0) return;
    float gx = 0, gy = 0;
    m_site_known = ground_under(nx, ny, gx, gy);
    if (m_site_known) {
        m_lot_site = site_empty_lot(m_site_map, *m_placing, gx / kCell, gy / kCell);
        meet_neighbor_lots(m_lot_site);
    }
    show_lot_site();
}

void NeighborhoodView::show_lot_site()
{
    m_lot_ghost.clear();
    if (!m_placing || !m_site_known) return;
    const LotSite& s = m_lot_site;
    // One model for each size, way round and colour (made once).
    int& model = m_lot_ghost_models[{s.size_x * 4 + s.front_edge, s.size_y, s.ok}];
    if (model == 0) {
        Model m;
        m.name = std::format("lot footprint {}x{} {}{}", s.size_x, s.size_y, s.front_edge, s.ok ? "" : " (can't go)");
        ModelMesh mesh = flat_square(s.size_x * kCell, s.size_y * kCell, 1);
        // One picture over the whole footprint.
        for (size_t v = 0; v < 4; ++v) {
            mesh.vertices[v * 8 + 6] = mesh.vertices[v * 8 + 0] / (s.size_x * kCell);
            mesh.vertices[v * 8 + 7] = mesh.vertices[v * 8 + 1] / (s.size_y * kCell);
        }
        mesh.material.texture = m.name;
        mesh.material.image = footprint_picture(s.size_x, s.size_y, s.front_edge, s.ok);
        mesh.material.blend = ModelMaterial::Blend::Alpha;
        mesh.material.lighting = false;
        mesh.material.filter = ModelMaterial::Filter::Bilinear;
        mesh.material.depth_bias = 4; // over the ground and the roads
        m.meshes.push_back(std::move(mesh));
        m.bounds_max[0] = s.size_x * kCell;
        m.bounds_max[1] = s.size_y * kCell;
        m.bounds_max[2] = 0.1f;
        model = m_model_renderer.add(m, true) + 1; // 0: not made yet
    }
    gfx::ModelInstance ghost;
    ghost.model = model - 1;
    // Over the ground there (its highest point), until it's levelled.
    float top = s.height;
    for (int y = std::max(0, s.y); y <= s.y + s.size_y && y <= m_site_map.cells_y; ++y) {
        for (int x = std::max(0, s.x); x <= s.x + s.size_x && x <= m_site_map.cells_x; ++x) top = std::max(top, m_site_map.height(x, y));
    }
    ghost.world = gfx::Mat4::game_to_view() * gfx::Mat4::translation(s.x * kCell, s.y * kCell, top + 0.1f);
    m_lot_ghost.push_back(ghost);
}

void NeighborhoodView::place_lot_click()
{
    if (!m_placing || !m_site_known) return;
    if (!m_lot_site.ok) {
        using P = LotSite::Problem;
        const char* why = m_lot_site.problem == P::NoRoad     ? "it must front a street"
                          : m_lot_site.problem == P::Overlaps ? "it would cover a lot or a street"
                          : m_lot_site.problem == P::Steep    ? "the ground there is too steep"
                          : m_lot_site.problem == P::Water    ? "it would be in the water"
                                                              : "it would run off the neighborhood";
        log::info("The lot can't go there: {}", why);
        return;
    }
    m_site_held = true;
    if (m_lot_placed) m_lot_placed();
    else cancel_lot_placement();
}

void NeighborhoodView::cancel_lot_placement()
{
    m_site_held = false;
    update_lot_site(m_site_mouse.first, m_site_mouse.second);
}

int32_t NeighborhoodView::create_lot(const std::string& name, bool community)
{
    if (!m_placing || !m_site_held || !m_lot_site.ok) return 0;
    int32_t id = 1;
    for (const LotRecord& lot : m_lots) id = std::max(id, lot.id + 1);
    for (const auto& [folder, lots] : m_created_lots) {
        for (const CreatedLot& c : lots) id = std::max(id, c.id + 1);
    }
    // Clear of any lot changed in Build mode, whichever neighborhood it's in.
    for (const auto& [other, arch] : m_edited_arch) id = std::max(id, other + 1);
    const CreatedLot lot{id, name, community, m_placing_size.first, m_placing_size.second, m_lot_site};
    m_site_held = false;
    if (!add_created_lot(lot)) {
        update_lot_site(m_site_mouse.first, m_site_mouse.second);
        return 0;
    }
    m_created_lots[m_hood_folder].push_back(lot);
    // The bin's pick is put back: nothing is carried now.
    m_placing.reset();
    m_placing_size = {};
    m_lot_ghost.clear();
    return id;
}

bool NeighborhoodView::add_created_lot(const CreatedLot& c, bool relay)
{
    const auto shape = empty_lot_shape(c.a, c.b);
    if (!shape) return false;
    // TSData/Res/LotTemplates, beside UserData/Neighborhoods/<the neighborhood>.
    const auto path = m_hood_folder.parent_path().parent_path().parent_path() / "LotTemplates" / lot_template_file(*shape, c.community);
    std::string error;
    const std::string path_id = path.generic_string();
    auto it = m_lot_packages.find(path_id);
    if (it == m_lot_packages.end()) {
        auto opened = DbpfPackage::open(path, error);
        it = m_lot_packages.emplace(path_id, opened ? std::make_unique<DbpfPackage>(std::move(*opened)) : nullptr).first;
    }
    if (!it->second) {
        log::warn("No lot template {}: {}", path.string(), error);
        return false;
    }
    const DbpfPackage& package = *it->second;
    // Its floors and ground (kept once Build mode changes them). The
    // template's ground rolls a little; a new lot is laid level, as the
    // neighborhood's ground is brought to meet it.
    if (!m_edited_arch.contains(c.id)) {
        auto arch = LotArchitecture::load(package, error);
        if (!arch) {
            log::warn("Lot template {} unreadable: {}", path.filename().string(), error);
            return false;
        }
        Array3D& e = arch->elevation;
        const size_t ground = static_cast<size_t>(std::max(0, arch->base_floor)) * e.width * e.height * e.element_size;
        if (e.element_size == 4 && ground + static_cast<size_t>(e.width) * e.height * 4 <= e.data.size()) {
            std::fill(e.data.begin() + static_cast<std::ptrdiff_t>(ground),
                e.data.begin() + static_cast<std::ptrdiff_t>(ground + static_cast<size_t>(e.width) * e.height * 4), uint8_t{0});
        }
        m_edited_arch[c.id] = std::move(*arch);
    }

    // Placed as the game places a lot: its own space has its front at -x
    // (where the template has it), turned to the front edge picked.
    const LotSite& s = c.site;
    const int turns = ((-s.front_edge % 4) + 4) % 4;
    const float w = shape->deep * kCell, d = shape->wide * kCell;
    float px = 0, py = 0;
    switch (turns) {
    case 3: px = w; break;
    case 1: py = d; break;
    case 2: px = w; py = d; break;
    default: break;
    }
    const gfx::Mat4 world = gfx::Mat4::translation(s.x * kCell, s.y * kCell, s.height) *
                            gfx::Mat4::rotation_z(static_cast<float>(-s.front_edge) * 3.14159265f / 2.0f) * gfx::Mat4::translation(-px, -py, 0);

    // Seen from the neighborhood: its grass (the template's ground), until
    // it's drawn in full. Not over its street row: the road there is the
    // neighborhood's, and where the street is shared with a lot across it,
    // at that lot's height, which may be below this one's.
    Model grass;
    grass.name = std::format("new lot {}", c.id);
    ModelMesh mesh = flat_square(w - kCell, d, 0.25f);
    for (size_t v = 0; v < 4; ++v) {
        mesh.vertices[v * 8 + 0] += kCell;
        mesh.vertices[v * 8 + 6] += kCell * 0.25f;
    }
    if (auto ground = LotGround::load(package, error)) mesh.material.texture = ground->textures.base + "_txtr";
    mesh.material.local = &package;
    mesh.material.depth_bias = 1; // a lot's ground over the neighborhood's
    grass.meshes.push_back(std::move(mesh));
    grass.bounds_max[0] = w;
    grass.bounds_max[1] = d;
    grass.bounds_max[2] = 0.1f;
    m_instances.push_back({m_model_renderer.add(grass), gfx::Mat4::game_to_view() * world});

    LotRecord rec;
    rec.id = c.id;
    rec.name = c.name;
    rec.x0 = s.x * kCell;
    rec.y0 = s.y * kCell;
    rec.x1 = rec.x0 + s.size_x * kCell;
    rec.y1 = rec.y0 + s.size_y * kCell;
    rec.z = s.height;
    rec.top = s.height;
    rec.instance = m_instances.size() - 1;
    rec.world = world;
    rec.package = &package;
    m_lots.push_back(std::move(rec));
    for (int x = s.x; x < s.x + s.size_x; ++x) {
        for (int y = s.y; y < s.y + s.size_y; ++y) {
            if (!m_site_map.roads.contains({x, y})) m_site_map.taken.insert({x, y});
        }
    }
    level_ground_for(s);
    if (relay) relay_roads();
    log::info("New {} lot {} \"{}\" ({}x{}, from {}) at cell {},{} facing edge {}", c.community ? "community" : "residential", c.id, c.name, c.a,
        c.b, path.filename().string(), s.x, s.y, s.front_edge);
    return true;
}

void NeighborhoodView::restore_created_lots()
{
    m_placing.reset();
    m_placing_size = {};
    m_site_held = false;
    m_lot_ghost.clear();
    m_lot_ghost_models.clear(); // the neighborhood's models were all let go
    auto made = m_created_lots.find(m_hood_folder);
    if (made == m_created_lots.end()) return;
    for (const CreatedLot& c : made->second) add_created_lot(c, false);
    relay_roads();
}

// A new lot's template keeps the water table of its rolling ground, which
// stands above the ground once that is laid level: sink it out of sight.
void NeighborhoodView::fit_new_lot_ground(int32_t lot, LotGround& ground) const
{
    auto made = m_created_lots.find(m_hood_folder);
    if (made == m_created_lots.end()) return;
    if (std::none_of(made->second.begin(), made->second.end(), [&](const CreatedLot& c) { return c.id == lot; })) return;
    if (ground.water.element_size != 4) return;
    const float sunk = -10.0f;
    for (size_t i = 0; i + 4 <= ground.water.data.size(); i += 4) std::memcpy(&ground.water.data[i], &sunk, 4);
}

// The lot whose ground takes in the neighborhood's ground point (x, y), in
// cells, edges included, other than the lot at the site s.
const NeighborhoodView::LotRecord* NeighborhoodView::lot_at_point(int x, int y, const LotSite& s) const
{
    constexpr float kEdge = 0.01f;
    const float px = x * kCell, py = y * kCell;
    for (const LotRecord& lot : m_lots) {
        if (std::abs(lot.x0 - s.x * kCell) < kEdge && std::abs(lot.y0 - s.y * kCell) < kEdge) continue; // the lot itself
        if (px >= lot.x0 - kEdge && px <= lot.x1 + kEdge && py >= lot.y0 - kEdge && py <= lot.y1 + kEdge) return &lot;
    }
    return nullptr;
}

// A lot across the street, or beside it on the same street, already holds
// the street at its height: the new lot is laid at that height too, so the
// road between them stays whole.
void NeighborhoodView::meet_neighbor_lots(LotSite& s) const
{
    for (int y = s.y; y <= s.y + s.size_y; ++y) {
        for (int x = s.x; x <= s.x + s.size_x; ++x) {
            const bool street = (s.front_edge == 0 && x <= s.x + 1) || (s.front_edge == 1 && y >= s.y + s.size_y - 1) ||
                                (s.front_edge == 2 && x >= s.x + s.size_x - 1) || (s.front_edge == 3 && y <= s.y + 1);
            if (!street) continue;
            if (const LotRecord* lot = lot_at_point(x, y, s)) {
                s.height = lot->z;
                return;
            }
        }
    }
}

void NeighborhoodView::level_ground_for(const LotSite& s)
{
    // The neighborhood's ground under the lot and round its edge, at the
    // lot's height, so the two meet without a step; but not where another
    // lot's ground (or its street) already is.
    if (m_site_terrain.heights.empty()) return;
    for (int y = s.y; y <= s.y + s.size_y; ++y) {
        for (int x = s.x; x <= s.x + s.size_x; ++x) {
            if (lot_at_point(x, y, s)) continue;
            m_site_terrain.heights[static_cast<size_t>(y) * m_site_terrain.grid_w + x] = s.height;
        }
    }
    m_site_map.heights = m_site_terrain.heights;
    m_terrain_dirty = true;
    // Trees, bushes and the like standing on it go.
    const float x0 = s.x * kCell, y0 = s.y * kCell, x1 = (s.x + s.size_x) * kCell, y1 = (s.y + s.size_y) * kCell;
    size_t gone = 0;
    for (size_t i = 0; i < m_decorations_end && i < m_instances.size(); ++i) {
        const gfx::Mat4& w = m_instances[i].world; // renderer space: x, height, game y
        if (!m_instances[i].visible || w.m[12] < x0 || w.m[12] > x1 || w.m[14] < y0 || w.m[14] > y1) continue;
        m_instances[i].visible = false;
        ++gone;
    }
    // And those put down from the Decorations panel.
    for (const HoodDecoration& d : m_hood_decos) {
        if (d.removed || d.instance >= m_instances.size() || d.x < x0 || d.x > x1 || d.y < y0 || d.y > y1) continue;
        if (m_instances[d.instance].visible) ++gone;
        m_instances[d.instance].visible = false;
    }
    if (gone) log::info("{} decorations cleared for the new lot", gone);
}

void NeighborhoodView::relay_roads()
{
    if (m_terrain_dirty) {
        m_terrain.upload(m_site_terrain);
        m_terrain_dirty = false;
    }
    // The street a lot comes with lies at the lot's height (see add_roads).
    if (m_roads_instance >= m_instances.size() || m_site_roads.empty()) return;
    const size_t before = m_instances.size();
    add_roads(m_site_roads, m_site_terrain.terrain_type);
    if (m_instances.size() != before + 1) return;
    m_model_renderer.remove(m_instances[m_roads_instance].model);
    m_instances[m_roads_instance].model = m_instances.back().model;
    m_instances.pop_back();
}

} // namespace genie
