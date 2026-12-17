#include "app/neighborhood_view.h"

#include "content/dbpf.h"
#include "content/hash.h"
#include "content/lot.h"
#include "content/lot_architecture.h"
#include "content/lot_object.h"
#include "content/scenegraph_texture.h"
#include "core/log.h"
#include "gfx/gl.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <utility>
#include <cmath>
#include <format>

namespace genie {
namespace {

// The game's world is left-handed; the renderer's space is right-handed, so the
// scene is mirrored along one ground axis on its way to the camera.
gfx::Vec3 mirror(const gfx::Vec3& v) { return {v.x, v.y, -v.z}; }

} // namespace

bool NeighborhoodView::init(std::string& error)
{
    if (!m_terrain.init(error) || !m_model_renderer.init(error)) return false;
    m_model_renderer.set_texture_loader([this](const std::string& name, const DbpfPackage* local, std::vector<uint8_t>& rgba, int& w, int& h) {
        std::string e;
        if (m_models.load_texture(name, rgba, w, h, e, local)) return true;
        log::debug("Texture {} unavailable: {}", name, e);
        return false;
    });
    return true;
}

bool NeighborhoodView::open(const Neighborhood& hood, std::string& error)
{
    auto pkg = DbpfPackage::open(hood.package_path, error);
    if (!pkg) return false;

    const DbpfEntry* entry = nullptr;
    for (const auto& e : pkg->entries()) {
        if (e.key.type == type_ids::NeighborhoodTerrain) {
            entry = &e;
            break;
        }
    }
    if (!entry) {
        error = "neighborhood package has no terrain";
        return false;
    }
    auto data = pkg->read(*entry, error);
    if (!data) return false;
    auto terrain = NeighborhoodTerrain::parse(*data, error);
    if (!terrain) return false;

    m_terrain.upload(*terrain);
    load_terrain_textures(terrain->terrain_type);
    load_decorations(*pkg, terrain->terrain_type);
    load_lots(*pkg, hood);
    m_name = hood.info.prefix;

    m_camera = gfx::OrbitCamera{};
    m_camera.target = mirror(m_terrain.center());
    m_camera.distance = m_terrain.extent() * 0.9f;

    const auto [mn, mx] = std::minmax_element(terrain->heights.begin(), terrain->heights.end());
    log::info("Opened {}: terrain {} {}x{} tiles, grid {}x{}, sea level {:.1f}, heights {:.1f}..{:.1f}",
        hood.info.prefix, terrain->terrain_type, terrain->width, terrain->height, terrain->grid_w, terrain->grid_h,
        terrain->sea_level, *mn, *mx);
    return true;
}

void NeighborhoodView::load_terrain_textures(const std::string& terrain_type)
{
    std::string type = terrain_type;
    for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // Texture names per terrain type in the game's scenegraph texture packages.
    const bool desert = type.find("desert") != std::string::npos;
    const char* smooth = desert ? "desert-smooth_txtr" : "nh-temperate-wet-00_txtr";
    const char* rough = desert ? "desert-rough_txtr" : "nh-temperate-drydry-00_txtr";
    const char* beach = "nh-test-beach_txtr";

    const std::pair<gfx::TerrainRenderer::Slot, const char*> wanted[] = {
        {gfx::TerrainRenderer::Smooth, smooth},
        {gfx::TerrainRenderer::Rough, rough},
        {gfx::TerrainRenderer::Beach, beach},
    };
    for (const auto& [slot, name] : wanted) {
        const ResourceKey key = key_from_name(name, group_ids::Scenegraph, type_ids::ScenegraphTexture);
        std::string error;
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        auto data = m_resources.read(key, error);
        auto tex = data ? ScenegraphTexture::parse(*data, error) : std::nullopt;
        const auto resolver = [this](const std::string& lifo) -> std::optional<std::vector<uint8_t>> {
            std::string e;
            return m_resources.read(key_from_name(lifo, group_ids::Scenegraph, type_ids::ScenegraphLifo), e);
        };
        if (tex && tex->decode_largest(rgba, w, h, error, resolver)) {
            m_terrain.set_texture(slot, w, h, rgba);
            log::info("Terrain texture {}: {}x{}", name, w, h);
        } else {
            log::warn("Terrain texture {} unavailable ({}); using a flat color", name, error);
        }
    }
}

int NeighborhoodView::model_id(const std::string& cres_name)
{
    if (auto it = m_model_ids.find(cres_name); it != m_model_ids.end()) return it->second;
    std::string error;
    int id = -1;
    if (auto model = m_models.load(cres_name, error)) id = m_model_renderer.add(*model);
    else log::debug("Model unavailable: {}", error);
    m_model_ids[cres_name] = id;
    return id;
}

void NeighborhoodView::load_decorations(const DbpfPackage& package, const std::string& terrain_type)
{
    m_instances.clear();
    m_model_ids.clear();
    m_architecture_models.clear();
    m_model_renderer.clear();

    std::optional<NeighborhoodDecorations> deco;
    std::string error = "no decorations resource";
    for (const auto& e : package.entries()) {
        if (e.key.type != type_ids::NeighborhoodDecorations) continue;
        if (auto data = package.read(e, error)) deco = NeighborhoodDecorations::parse(*data, error);
        break;
    }
    if (!deco) {
        log::warn("Neighborhood decorations unavailable: {}", error);
        return;
    }
    if (!m_objects_loaded) {
        size_t failures = 0;
        m_objects = load_neighborhood_objects(m_resources, &failures);
        m_objects_loaded = true;
        log::info("Neighborhood objects: {} known, {} unreadable", m_objects.size(), failures);
    }

    const gfx::Mat4 to_view = gfx::Mat4::game_to_view();
    size_t placed = 0, missing = 0;
    auto place = [&](const ObjectDecoration& o) {
        const auto it = m_objects.find(o.guid);
        const int id = it == m_objects.end() ? -1 : model_id(it->second);
        if (id < 0) {
            ++missing;
            return;
        }
        const float rad = o.rotation_deg * 3.14159265f / 180.0f;
        m_instances.push_back({id, to_view * gfx::Mat4::translation(o.position.x, o.position.y, o.position.z) * gfx::Mat4::rotation_z(rad)});
        ++placed;
    };
    for (const auto& o : deco->flora) place(o);
    for (const auto& o : deco->props) place(o);
    for (const auto& b : deco->bridges) {
        const int id = model_id(b.model_name());
        if (id < 0) {
            ++missing;
            continue;
        }
        const auto& p = b.road.position;
        const gfx::Mat4 world = gfx::Mat4::translation(p.x + b.offset[0], p.y + b.offset[1], p.z + b.offset[2]) *
            gfx::Mat4::rotation(b.orientation[0], b.orientation[1], b.orientation[2], b.orientation[3]);
        m_instances.push_back({id, to_view * world});
        ++placed;
    }
    add_roads(deco->roads, terrain_type);

    log::info("Decorations: {} flora, {} props, {} bridges, {} road tiles; {} placed from {} models, {} missing; {} textures ({} missing)",
        deco->flora.size(), deco->props.size(), deco->bridges.size(), deco->roads.size(), placed, m_model_ids.size(), missing,
        m_model_renderer.texture_count(), m_model_renderer.missing_texture_count());
}

void NeighborhoodView::load_lots(const DbpfPackage& package, const Neighborhood& hood)
{
    m_lot_contents_start = 0;
    m_lots.clear();
    m_hovered = m_selected = -1;
    size_t lots = 0, placed = 0, no_package = 0, no_model = 0, unreadable = 0;
    for (const auto& e : package.entries()) {
        if (e.key.type != type_ids::LotInfo) continue;
        ++lots;
        std::string error;
        auto data = package.read(e, error);
        auto lot = data ? LotInfo::parse(*data, error) : std::nullopt;
        if (!lot) {
            ++unreadable;
            log::debug("Lot info unreadable: {}", error);
            continue;
        }

        const auto path = hood.folder() / "Lots" / std::format("{}_Lot{}.package", hood.info.prefix, lot->lot_id);
        const std::string path_id = path.generic_string();
        auto it = m_lot_packages.find(path_id);
        if (it == m_lot_packages.end()) {
            auto opened = DbpfPackage::open(path, error);
            it = m_lot_packages.emplace(path_id, opened ? std::make_unique<DbpfPackage>(std::move(*opened)) : nullptr).first;
        }
        if (!it->second) {
            ++no_package;
            continue;
        }

        // The neighborhood view of a lot is its "imposter" model, built facing
        // the way the lot faced when it was created.
        auto model = m_models.load_local(*it->second, "imposter_cres", error);
        if (!model) {
            ++no_model;
            log::debug("Lot {} has no imposter: {}", lot->lot_id, error);
            continue;
        }
        const int id = m_model_renderer.add(*model);

        // Turn the imposter to the lot's current front edge about the corner
        // that keeps it inside the lot's footprint.
        const int turns = static_cast<int>(lot->creation_front_edge) - static_cast<int>(lot->front_edge);
        const float w = lot->width * NeighborhoodTerrain::kGridSize;
        const float d = lot->depth * NeighborhoodTerrain::kGridSize;
        float px = 0, py = 0;
        switch (((turns % 4) + 4) % 4) {
        case 3: px = w; break;
        case 1: py = d; break;
        case 2: px = w; py = d; break;
        default: break;
        }
        const gfx::Mat4 world = gfx::Mat4::translation(lot->location_x * NeighborhoodTerrain::kGridSize,
                                    lot->location_y * NeighborhoodTerrain::kGridSize, lot->height) *
            gfx::Mat4::rotation_z(turns * 3.14159265f / 2.0f) * gfx::Mat4::translation(-px, -py, 0);
        m_instances.push_back({id, gfx::Mat4::game_to_view() * world});
        ++placed;

        // Footprint: a quarter turn swaps the lot's width and depth.
        LotRecord rec;
        rec.id = lot->lot_id;
        rec.name = lot->name;
        rec.x0 = lot->location_x * NeighborhoodTerrain::kGridSize;
        rec.y0 = lot->location_y * NeighborhoodTerrain::kGridSize;
        const bool quarter = (((turns % 4) + 4) % 4) % 2 == 1;
        rec.x1 = rec.x0 + (quarter ? d : w);
        rec.y1 = rec.y0 + (quarter ? w : d);
        rec.z = lot->height;
        rec.instance = m_instances.size() - 1;
        rec.world = world;
        rec.package = it->second.get();
        m_lots.push_back(std::move(rec));
    }
    log::info("Lots: {} in neighborhood, {} placed, {} without a package, {} without an imposter, {} unreadable",
        lots, placed, no_package, no_model, unreadable);
}

void NeighborhoodView::add_roads(const std::vector<RoadDecoration>& roads, const std::string& terrain_type)
{
    std::string type = terrain_type;
    for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const char* prefix = "new_roads_";
    if (type.find("desert") != std::string::npos) prefix = "desert_roads_";
    else if (type.find("concrete") != std::string::npos) prefix = "concrete_roads_";
    else if (type.find("dirt") != std::string::npos) prefix = "dirt_roads_";

    // Corner UVs for a straight piece; other pieces use the same square turned
    // by a quarter step so the painted connections line up with neighbours.
    static constexpr float kBase[4][2] = {{1, 1}, {1, 0}, {0, 0}, {0, 1}};
    auto quarter_turns = [](uint8_t c) {
        int count = 0;
        for (int b = 0; b < 4; ++b) count += (c >> b) & 1;
        int turns = (c & 1) ? 3 : 0;
        if (count == 1) {
            if (c == 4) turns = 1;
            else if (c == 2) turns = 2;
        } else if (count == 2) {
            if (c == 12) turns = 1;
            else if (c == 9) turns = 0;
            else if (c == 6) turns = 2;
        } else if (count == 3) {
            if (c == 13) turns = 1;
            else if (c == 11) turns = 0;
            else if (c == 14) turns = 2;
        }
        return turns;
    };

    // One mesh per road texture, so each draws with a single call.
    std::unordered_map<std::string, ModelMesh> meshes;
    for (const auto& r : roads) {
        ModelMesh& mesh = meshes[r.texture_name(prefix, "_txtr")];
        mesh.material.texture = r.texture_name(prefix, "_txtr");
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size() / 8);
        const int turns = quarter_turns(r.connections);
        for (int i = 0; i < 4; ++i) {
            const float* uv = kBase[(i + turns) % 4];
            // Lifted slightly so the flat quad stays above the terrain surface.
            mesh.vertices.insert(mesh.vertices.end(), {r.corners[i][0], r.corners[i][1], r.corners[i][2] + 0.4f, 0, 0, 1, uv[0], uv[1]});
        }
        mesh.indices.insert(mesh.indices.end(), {base + 0, base + 2, base + 3, base + 2, base + 0, base + 1});
    }
    Model model;
    model.name = "roads";
    for (auto& [name, mesh] : meshes) model.meshes.push_back(std::move(mesh));
    if (!model.meshes.empty()) m_instances.push_back({m_model_renderer.add(model, true), gfx::Mat4::game_to_view()});
}

int NeighborhoodView::pick_lot(float nx, float ny) const
{
    // Ray through the cursor, from the near to the far plane, in world space
    // (the renderer's Y-up space, before the mirror applied in draw()).
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Vec3 a = m_inverse_vp.project({cx, cy, -1});
    const gfx::Vec3 b = m_inverse_vp.project({cx, cy, 1});
    int best = -1;
    float best_t = 2;
    for (size_t i = 0; i < m_lots.size(); ++i) {
        const LotRecord& lot = m_lots[i];
        // Test against the lot's ground plane and a plane a storey above, so
        // pointing at a wall counts too.
        for (const float lift : {0.0f, 6.0f}) {
            const float h = lot.z + lift;
            if ((a.y - h) * (b.y - h) > 0) continue;
            const float t = (h - a.y) / (b.y - a.y);
            const float gx = a.x + (b.x - a.x) * t;
            const float gy = a.z + (b.z - a.z) * t; // view z = game y
            if (gx >= lot.x0 && gx <= lot.x1 && gy >= lot.y0 && gy <= lot.y1 && t < best_t) {
                best_t = t;
                best = static_cast<int>(i);
            }
        }
    }
    return best;
}

void NeighborhoodView::set_highlights()
{
    for (size_t i = 0; i < m_lots.size(); ++i) {
        auto& inst = m_instances[m_lots[i].instance];
        // In the lot view the imposter's walls and roof give way to the real objects.
        inst.ground_only = static_cast<int>(i) == m_selected;
        inst.highlight = static_cast<int>(i) == m_selected ? 0.0f : static_cast<int>(i) == m_hovered ? 0.6f : 0.0f;
    }
}

void NeighborhoodView::select_lot(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= m_lots.size()) return;
    if (m_selected < 0) m_saved_camera = m_camera_moving ? m_camera_goal : m_camera;
    m_selected = index;
    const LotRecord& lot = m_lots[static_cast<size_t>(index)];
    m_camera_goal = m_camera;
    m_camera_goal.target = mirror({(lot.x0 + lot.x1) / 2, lot.z, (lot.y0 + lot.y1) / 2});
    m_camera_goal.distance = std::max(lot.x1 - lot.x0, lot.y1 - lot.y0) * 1.3f + 25.0f;
    m_camera_goal.pitch = 0.6f;
    m_camera_moving = true;
    unload_lot_contents();
    load_lot_contents(lot);
    set_highlights();
    log::info("Opened lot {} ({}x{})", lot.id, (lot.x1 - lot.x0) / NeighborhoodTerrain::kGridSize, (lot.y1 - lot.y0) / NeighborhoodTerrain::kGridSize);
}

void NeighborhoodView::load_lot_contents(const LotRecord& lot)
{
    m_lot_contents_start = m_instances.size();
    if (!lot.package) return;
    const gfx::Mat4 to_view = gfx::Mat4::game_to_view();
    size_t objects = 0, placed = 0, missing = 0, unreadable = 0;
    for (const auto& e : lot.package->entries()) {
        if (e.key.type != type_ids::LotObject) continue;
        ++objects;
        std::string error;
        auto data = lot.package->read(e, error);
        auto obj = data ? LotObject::parse(*data, error) : std::nullopt;
        if (!obj) {
            ++unreadable;
            log::debug("Lot object unreadable: {}", error);
            continue;
        }
        const int id = obj->resource.empty() ? -1 : model_id(obj->resource + "_cres");
        if (id < 0) {
            ++missing;
            continue;
        }
        const gfx::Mat4 local = gfx::Mat4::translation(obj->position[0], obj->position[1], obj->position[2]) *
            gfx::Mat4::rotation(obj->rotation[0], obj->rotation[1], obj->rotation[2], obj->rotation[3]);
        m_instances.push_back({id, to_view * lot.world * local});
        ++placed;
    }
    log::info("Lot {}: {} objects, {} placed, {} without a model, {} unreadable", lot.id, objects, placed, missing, unreadable);

    int architecture = -1;
    if (auto it = m_architecture_models.find(lot.id); it != m_architecture_models.end()) architecture = it->second;
    else architecture = m_architecture_models[lot.id] = architecture_model(lot);
    if (architecture >= 0) m_instances.push_back({architecture, to_view * lot.world});
}

int NeighborhoodView::architecture_model(const LotRecord& lot)
{
    std::string error;
    auto arch = LotArchitecture::load(*lot.package, error);
    if (!arch) {
        log::warn("Lot {} floors and walls unavailable: {}", lot.id, error);
        return -1;
    }
    if (!arch->walls_error.empty()) log::warn("Lot {} walls unavailable: {}", lot.id, arch->walls_error);
    if (!m_catalog_loaded) {
        size_t failures = 0;
        m_catalog_materials = load_catalog_materials(m_resources, failures);
        m_catalog_loaded = true;
        log::info("Catalog: {} entries with a material ({} unreadable)", m_catalog_materials.size(), failures);
    }
    const auto catalog = [this](uint32_t guid) -> const std::string* {
        auto it = m_catalog_materials.find(guid);
        return it == m_catalog_materials.end() ? nullptr : &it->second;
    };
    const auto floors = build_floors(*arch, [&](const std::string& value) { return floor_material_name(value, catalog); });
    const auto walls = build_walls(*arch, [&](const std::string& value) { return wall_material_name(value, catalog); });

    Model model;
    model.name = std::format("lot{}_architecture", lot.id);
    size_t missing = 0;
    // A shared material, or a plain one around the texture of the same name
    // (the game builds those for the floor edge and the fallback grid).
    auto resolve = [&](const std::string& name, const char* fallback) {
        if (auto m = m_models.shared_material(name)) return *m;
        if (name != fallback) {
            ++missing;
            if (auto m = m_models.shared_material(fallback)) return *m;
        }
        ModelMaterial plain;
        plain.texture = std::string(fallback) + "_txtr";
        for (float& d : plain.diffuse) d = 0.8f;
        return plain;
    };
    auto add_meshes = [&](const std::vector<LotMesh>& meshes, const char* fallback, int depth_bias) {
        for (const LotMesh& g : meshes) {
            ModelMesh mesh;
            const bool generated = g.material == kFloorEdgeMaterial;
            mesh.material = resolve(g.material, generated ? kFloorEdgeMaterial : fallback);
            mesh.material.depth_bias = depth_bias;
            mesh.vertices = g.vertices;
            mesh.indices = g.indices;
            model.meshes.push_back(std::move(mesh));
        }
    };
    add_meshes(floors, kFloorFallbackMaterial, 2); // floors sit over the lot's ground
    const size_t floor_tris = model.triangle_count();
    add_meshes(walls, kWallFallbackMaterial, 0);
    if (model.meshes.empty()) return -1;
    log::info("Lot {}: {} floor and {} wall materials ({} missing), {} floor and {} wall triangles, {} wall segments, base level {}",
        lot.id, floors.size(), walls.size(), missing, floor_tris, model.triangle_count() - floor_tris, arch->wall_graph.lines.size(),
        arch->base_floor);
    return m_model_renderer.add(model);
}

void NeighborhoodView::unload_lot_contents()
{
    if (m_lot_contents_start > 0 && m_lot_contents_start <= m_instances.size()) m_instances.resize(m_lot_contents_start);
    m_lot_contents_start = 0;
}

bool NeighborhoodView::on_escape()
{
    if (m_selected < 0) return false;
    unload_lot_contents();
    m_selected = -1;
    m_camera_goal = m_saved_camera;
    m_camera_moving = true;
    set_highlights();
    return true;
}

std::string NeighborhoodView::status_text() const
{
    auto name_of = [this](int i) {
        const LotRecord& lot = m_lots[static_cast<size_t>(i)];
        return lot.name.empty() ? std::format("Lot {}", lot.id) : lot.name;
    };
    if (m_selected >= 0) return name_of(m_selected) + "   (Esc: back to the neighborhood)";
    if (m_hovered >= 0) return name_of(m_hovered) + "   (click to open)";
    return {};
}

void NeighborhoodView::handle_event(const SDL_Event& ev)
{
    switch (ev.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (ev.button.button == SDL_BUTTON_LEFT) {
            m_rotating = true;
            m_drag = 0;
        }
        if (ev.button.button == SDL_BUTTON_RIGHT || ev.button.button == SDL_BUTTON_MIDDLE) m_panning = true;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ev.button.button == SDL_BUTTON_LEFT) {
            m_rotating = false;
            // A click (not a drag) on a lot opens it.
            if (m_drag < 5 && m_hovered >= 0 && m_hovered != m_selected) select_lot(m_hovered);
        }
        if (ev.button.button == SDL_BUTTON_RIGHT || ev.button.button == SDL_BUTTON_MIDDLE) m_panning = false;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (SDL_Window* win = SDL_GetWindowFromID(ev.motion.windowID)) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(win, &ww, &wh);
            if (ww > 0 && wh > 0) {
                const int hovered = pick_lot(ev.motion.x / ww, ev.motion.y / wh);
                if (hovered != m_hovered) {
                    m_hovered = hovered;
                    set_highlights();
                }
            }
        }
        if (m_rotating) m_drag += std::fabs(ev.motion.xrel) + std::fabs(ev.motion.yrel);
        if (m_rotating && m_drag >= 5) {
            m_camera_moving = false;
            m_camera.yaw -= ev.motion.xrel * 0.005f;
            m_camera.pitch = std::clamp(m_camera.pitch + ev.motion.yrel * 0.005f, 0.15f, 1.5f);
        } else if (m_panning) {
            m_camera_moving = false;
            const float k = m_camera.distance * 0.0015f;
            m_camera.pan(-ev.motion.xrel * k, ev.motion.yrel * k);
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (m_camera_moving) {
            m_camera = m_camera_goal;
            m_camera_moving = false;
        }
        m_camera.distance = std::clamp(m_camera.distance * std::pow(0.9f, ev.wheel.y), 60.0f, m_terrain.extent() * 2.5f);
        break;
    default:
        break;
    }
}

void NeighborhoodView::update(double dt)
{
    if (m_camera_moving) {
        // Ease toward the goal; user input below still applies on top.
        const float k = 1.0f - std::exp(-8.0f * static_cast<float>(dt));
        auto lerp = [k](float a, float b) { return a + (b - a) * k; };
        m_camera.target = {lerp(m_camera.target.x, m_camera_goal.target.x), lerp(m_camera.target.y, m_camera_goal.target.y),
            lerp(m_camera.target.z, m_camera_goal.target.z)};
        m_camera.distance = lerp(m_camera.distance, m_camera_goal.distance);
        m_camera.pitch = lerp(m_camera.pitch, m_camera_goal.pitch);
        m_camera.yaw = lerp(m_camera.yaw, m_camera_goal.yaw);
        const gfx::Vec3 d = m_camera.target - m_camera_goal.target;
        if (gfx::dot(d, d) < 0.01f && std::fabs(m_camera.distance - m_camera_goal.distance) < 0.1f) {
            m_camera = m_camera_goal;
            m_camera_moving = false;
        }
    }
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const float speed = m_camera.distance * 0.8f * static_cast<float>(dt);
    float right = 0, forward = 0;
    if (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT]) right -= speed;
    if (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT]) right += speed;
    if (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP]) forward += speed;
    if (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN]) forward -= speed;
    if (right != 0 || forward != 0 || keys[SDL_SCANCODE_Q] || keys[SDL_SCANCODE_E]) m_camera_moving = false;
    if (right != 0 || forward != 0) m_camera.pan(right, forward);
    if (keys[SDL_SCANCODE_Q]) m_camera.yaw += 1.2f * static_cast<float>(dt);
    if (keys[SDL_SCANCODE_E]) m_camera.yaw -= 1.2f * static_cast<float>(dt);
}

void NeighborhoodView::draw(int width, int height)
{
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(0.55f, 0.70f, 0.85f, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    const float aspect = height > 0 ? static_cast<float>(width) / height : 1.0f;
    gfx::Mat4 flip;
    flip.m[10] = -1;
    const gfx::Mat4 vp = m_camera.projection(aspect) * m_camera.view() * flip;
    m_inverse_vp = vp.inverse();
    m_terrain.draw_ground(vp);
    m_model_renderer.draw(vp, m_instances, {0.4f, 0.8f, 0.3f});
    m_terrain.draw_water(vp, mirror(m_camera.eye()));
}

} // namespace genie
