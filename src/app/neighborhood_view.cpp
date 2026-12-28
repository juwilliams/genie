#include "app/neighborhood_view.h"

#include "content/dbpf.h"
#include "content/hash.h"
#include "content/image.h"
#include "content/lot.h"
#include "content/lot_architecture.h"
#include "content/lot_openings.h"
#include "content/lot_roof.h"
#include "content/lot_fences.h"
#include "content/lot_terrain.h"
#include "content/lot_object.h"
#include "content/scenegraph_texture.h"
#include "core/log.h"
#include "gfx/gl.h"

#include <charconv>
#include <SDL3/SDL.h>

#include <algorithm>
#include <unordered_set>
#include <tuple>
#include <set>
#include <map>
#include <cctype>
#include <utility>
#include <cmath>
#include <format>

namespace genie {
namespace {

// The street a lot comes with: its ground's road_* and sidewalk floors (by
// their floor map value: a walkway bought from the catalog can share the
// sidewalk's material, and stays).
bool is_street_floor(const std::string& value)
{
    return value.starts_with("road") || value == "sidewalk";
}
// What build_floors files a street tile under, to be left out.
constexpr const char* kStreetFloor = "(street)";

// The game's world is left-handed; the renderer's space is right-handed, so the
// scene is mirrored along one ground axis on its way to the camera.
gfx::Vec3 mirror(const gfx::Vec3& v) { return {v.x, v.y, -v.z}; }

// Group of the game's lighting images (TSData/Res/Lighting).
constexpr uint32_t kLightMapGroup = 0x8BA01057;

// A flame's model: without meshes, it only carries its effects.
constexpr const char* kFlameModel = "fireHolder";

} // namespace

bool NeighborhoodView::init(std::string& error)
{
    if (!m_terrain.init(error) || !m_model_renderer.init(error) || !m_lot_terrain.init(error)) return false;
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
    index_hood_ambience(*terrain);
    load_terrain_textures(terrain->terrain_type);
    load_decorations(*pkg);
    load_lots(*pkg, hood);
    add_roads(m_road_tiles, terrain->terrain_type);
    // Where new lots can go, and those placed earlier this session.
    m_hood_folder = hood.folder();
    index_lot_sites(*terrain, m_road_tiles);
    restore_created_lots();
    restore_decoration_edits();
    m_road_tiles.clear();
    m_name = hood.info.prefix;

    m_camera = gfx::OrbitCamera{};
    m_camera.target = mirror(m_terrain.center());
    m_camera.distance = m_terrain.extent() * 0.9f;
    m_selected = -1;
    set_camera_limits();
    m_rig.snap(m_camera);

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
    // The game's neighbourhood light map, which lights the terrain by its slope.
    const gfx::LightingState* hood = gfx::lighting_state("neighbourhood");
    if (hood && hood->light_map) {
        std::string error;
        const ResourceKey key{type_ids::Image, kLightMapGroup, hood->light_map, 0};
        auto data = m_resources.read(key, error);
        auto image = data ? decode_image(*data, error) : std::nullopt;
        if (image) {
            m_terrain.set_texture(gfx::TerrainRenderer::LightMap, image->width, image->height, image->rgba);
        } else {
            log::warn("Neighbourhood light map {:08x} unavailable ({})", hood->light_map, error);
        }
    }
}

int NeighborhoodView::model_id(const std::string& cres_name)
{
    if (auto it = m_model_ids.find(cres_name); it != m_model_ids.end()) return it->second;
    std::string error;
    int id = -1;
    if (auto model = m_models.load(cres_name, error)) {
        id = m_model_renderer.add(*model);
        note_glows(id, *model);
        note_bounds(id, *model);
        note_mirror(id, *model);
    } else {
        log::debug("Model unavailable: {}", error);
    }
    m_model_ids[cres_name] = id;
    return id;
}

int NeighborhoodView::decoration_model(const std::string& cres_name)
{
    std::string error;
    const auto model = m_models.load(cres_name, error);
    if (!model || model->effects.empty()) return model_id(cres_name);
    const std::string key = cres_name + "#effects";
    if (auto it = m_model_ids.find(key); it != m_model_ids.end()) return it->second;
    Model shown = *model;
    shown.meshes.clear();
    const int id = m_model_renderer.add(shown);
    note_bounds(id, *model);
    return m_model_ids[key] = id;
}

namespace {
// Wall shadows: vertical shadow planes an object casts on a wall beside it,
// named for the side ("northwallshadow", ...). The game shows one only where
// a wall stands.
bool is_wall_shadow(const std::string& part)
{
    std::string p = part;
    for (char& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return p.find("wallshadow") != std::string::npos;
}
} // namespace

namespace {
// The part of a counter a sink cuts (the counter's "cutoutSubset").
bool is_counter_top(const std::string& part)
{
    std::string p = part;
    for (char& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return p == "countertop";
}
} // namespace

void NeighborhoodView::cut_counter_top(ModelMesh& mesh, const std::string& mask)
{
    std::string error;
    std::vector<uint8_t> cut, base;
    int mw = 0, mh = 0, bw = 0, bh = 0;
    if (!m_models.load_texture(mask + "_txtr", cut, mw, mh, error) || mw <= 0 || mh <= 0) {
        log::debug("Counter cutout {} unavailable: {}", mask, error);
        return;
    }
    const bool textured = !mesh.material.texture.empty() &&
                          m_models.load_texture(mesh.material.texture, base, bw, bh, error, mesh.material.local) && bw > 0 && bh > 0;
    // The counter top's own texture, with the mask (at the same coordinates) as its alpha.
    auto image = std::make_shared<ModelImage>();
    image->width = std::max(textured ? bw : 1, mw);
    image->height = std::max(textured ? bh : 1, mh);
    image->rgba.resize(static_cast<size_t>(image->width) * image->height * 4, 255);
    for (int y = 0; y < image->height; ++y) {
        for (int x = 0; x < image->width; ++x) {
            uint8_t* out = &image->rgba[(static_cast<size_t>(y) * image->width + x) * 4];
            if (textured) {
                const size_t b = (static_cast<size_t>(y * bh / image->height) * bw + x * bw / image->width) * 4;
                std::copy(&base[b], &base[b] + 3, out);
            }
            out[3] = cut[(static_cast<size_t>(y * mh / image->height) * mw + x * mw / image->width) * 4 + 3];
        }
    }
    mesh.material.texture = (textured ? mesh.material.texture : std::string("untextured")) + "#cut:" + mask;
    mesh.material.image = std::move(image);
    mesh.material.alpha_test = true;
    mesh.material.alpha_ref = 0.5f;
}

void NeighborhoodView::note_glows(int id, const Model& model)
{
    // One light per glow mesh, at the middle of its bounds.
    std::vector<gfx::PointLight> points;
    for (const ModelMesh& mesh : model.meshes) {
        if (!mesh.material.night_only || mesh.indices.empty()) continue;
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (uint32_t i : mesh.indices) {
            const float* v = &mesh.vertices[static_cast<size_t>(i) * 8];
            for (int a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], v[a]);
                hi[a] = std::max(hi[a], v[a]);
            }
        }
        const gfx::Vec3 c{(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
        // Several glow meshes of one lamp count once.
        bool near = false;
        for (const gfx::PointLight& p : points) near = near || gfx::dot(p.position - c, p.position - c) < 0.25f;
        if (near) continue;
        // A street lamp's tall cone of light: brightest on the ground it
        // comes down on, wider and stronger than a lamp in a room.
        const float tall = hi[2] - lo[2];
        if (tall > 2.5f && std::min(hi[0] - lo[0], hi[1] - lo[1]) > 2.0f) points.push_back({{c.x, c.y, c.z - tall * 0.3f}, tall * 2.0f, 1.8f});
        else points.push_back({c, 4.5f});
    }
    // Every third lamp has no glow drawn about it (the loft and studio floor
    // lamps, paper shades, garden lights): lit from where its bulb is.
    if (points.empty()) {
        for (const auto& at : model.lights) points.push_back({{at[0], at[1], at[2]}, 4.5f});
    }
    if (id >= 0 && !points.empty()) m_glow_points[id] = std::move(points);
}

void NeighborhoodView::start_live_mode(const LotRecord& lot)
{
    // Each object's "Start Live Mode" (its function table's entry 33), as
    // the game runs it when a lot is played: a dining chair at a table
    // pushes itself in (its model's rest pose is pulled out, and its get-in
    // and get-out animations start and end pushed in). Its animations are
    // shown at their end.
    constexpr size_t kStartLiveMode = 33;
    const auto& pickables = m_lot_pickables[lot.id];
    std::vector<int16_t> ids;
    for (const auto& [id, o] : m_vm_objects) {
        if (!o.person && o.private_group) ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    // An object whose definition is newer than the one it was saved with
    // (its definition's "object version" above its saved object data 58) is
    // set up again by its Init (entry 0): a lot from an older game keeps the
    // old object categories, so a dining table saved as 19 is 35 once set up
    // again, and the chairs beside it know it as a table.
    // (Objects the lot saved no state for are made older than any: they're
    // set up for the first time so.)
    // The others run their Load (entry 2), as the game does for each object
    // it reads from a save: a fridge counts the food in the lot's fridges
    // into the family's food token, which a shop's Buy reads on a community
    // lot to know there's room for the groceries.
    constexpr size_t kInit = 0, kLoad = 2, kObjectVersion = 58, kDefinitionVersion = 49;
    size_t upgraded = 0;
    for (const int16_t id : ids) {
        const VmObject& o = m_vm_objects[id];
        if (o.data.size() <= kObjectVersion || o.definition[kDefinitionVersion] <= o.data[kObjectVersion]) {
            m_vm.run_entry(id, kLoad, [](const SimAntics::PlanStep&) {});
            continue;
        }
        m_vm.run_entry(id, kInit, [](const SimAntics::PlanStep&) {});
        VmObject& after = m_vm_objects[id]; // the script may have made objects
        after.data[kObjectVersion] = static_cast<int16_t>(after.definition[kDefinitionVersion]);
        ++upgraded;
    }
    if (upgraded) log::info("{} objects newer than their save were set up again", upgraded);
    // A stove sets how good it is to cook on (its function score, object
    // data 32) as its main script starts, which the game does as the lot
    // opens; the lot saves it as 0. Lot objects' main scripts don't run
    // here, so that first step is taken: without it a Sim making toaster
    // pastries found nothing to cook them on and gave up.
    size_t scored = 0;
    for (const int16_t id : ids) {
        if (m_vm.run_named(id, "Sub - Update Function Scores") || m_vm.run_named(id, "Sub - Update Function Score")) ++scored;
    }
    if (scored) log::debug("{} objects set their function scores", scored);
    // A shop's register brings its clerk as its main script starts. Without
    // it there was nobody behind the counter until a Sim came to pay.
    for (const int16_t id : ids) {
        const VmObject& o = m_vm_objects[id];
        if (o.private_group && m_behaviors.find_by_name(o.private_group, "CT - Create Clerk")) m_vm.pending_mains.push_back(id);
    }
    // A phone booth's main script hangs its handset on it, and the shops'
    // booths are saved without one: a Sim calling a taxi reached for
    // nothing and gave up.
    constexpr uint32_t kPhones = 0x7FB208FA; // the phones' shared scripts
    for (const int16_t id : ids) {
        const VmObject& o = m_vm_objects[id];
        if (o.person || o.semi_group != kPhones || o.attributes.empty()) continue;
        if (!o.attributes[0] || !m_vm_objects.contains(o.attributes[0])) m_vm.pending_mains.push_back(id);
    }
    // A chair's pose isn't saved, so it's drawn as its model rests: pulled
    // out. Its scripts' record (semi-attribute 11: 0 out, 2 in) is made to
    // match, so one saved pushed in at a table pushes itself in again, with
    // its animation, rather than staying out while its scripts think it in.
    static const uint32_t kChairs = group_hash("ChairGlobals");
    constexpr size_t kChairState = 11;
    for (const int16_t id : ids) {
        VmObject& o = m_vm_objects[id];
        if (o.semi_group == kChairs && o.semi_attributes.size() > kChairState) o.semi_attributes[kChairState] = 0;
    }
    size_t posed = 0;
    for (const int16_t id : ids) {
        m_vm.run_entry(id, kStartLiveMode, [&](const SimAntics::PlanStep& st) {
            if (st.object_animation.empty()) return;
            const Pickable* p = nullptr;
            for (const Pickable& q : pickables) {
                if (q.object_id == static_cast<uint16_t>(st.object ? st.object : id)) p = &q;
            }
            if (!p || !play_object_animation(p->offset, p->resource, st.object_animation, false, st.mirrored, st.backwards)) return;
            const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(lot.id)) << 32 | p->offset;
            if (auto a = m_animated_objects.find(key); a != m_animated_objects.end() && a->second.animation) {
                a->second.time = a->second.animation->seconds(); // at its end
                ++posed;
            }
        });
    }
    if (posed) log::info("Start Live Mode: {} objects took their pose (chairs pushed in)", posed);
}

void NeighborhoodView::load_vm_objects(const LotRecord& lot)
{
    m_vm_objects.clear();
    m_vm.take_lot_run(); // (another lot's: over, unless it was kept)
    std::string error;
    auto states = load_object_states(*lot.package, error);
    if (states.empty()) {
        log::info("Lot {}: no saved object state for scripts ({})", lot.id, error);
        return;
    }
    // The game leaves a removed object's record in the file, under a number it
    // may since have given another: a stair step in the Goths' house has the
    // fridge that stood across the room before, and scripts looking for a
    // fridge took the stairs. One that isn't where its object is, is dropped,
    // and the object set up afresh below.
    std::vector<uint16_t> afresh;
    m_drawn_parts.clear();
    // The kinds there is just one of on the lot (see part_span).
    m_lone_sets.clear();
    {
        constexpr size_t kPartSet = 10, kSection = 11;
        std::map<std::pair<uint32_t, uint16_t>, std::set<uint32_t>> parts;
        std::set<std::pair<uint32_t, uint16_t>> several;
        for (const auto& [id, guid] : object_guids(*lot.package)) {
            const ObjectDefinition* def = m_definitions.find(guid);
            if (!def || def->fields[kPartSet] == 0 || def->fields[kSection] == 0xFFFF) continue;
            const std::pair<uint32_t, uint16_t> set{def->group, def->fields[kPartSet]};
            if (!parts[set].insert(guid).second) several.insert(set);
        }
        for (const auto& [set, all] : parts) {
            if (all.size() > 1 && !several.contains(set)) m_lone_sets.insert(set);
        }
    }
    if (const auto spots = m_lot_saved_spots.find(lot.id); spots != m_lot_saved_spots.end()) {
        constexpr float kApart = 1.5f;
        constexpr size_t kPartSet = 10, kSection = 11;
        const auto guids = object_guids(*lot.package);
        const auto definition = [&](uint16_t id) {
            const auto g = guids.find(id);
            return g == guids.end() ? nullptr : m_definitions.find(g->second);
        };
        const auto stale = [&](uint16_t id, const ObjectState& state) {
            const ObjectDefinition* def = definition(id);
            if (!def) return false;
            const auto apart = [&](const SavedSpot& spot) { return std::hypot(spot.x - state.x, spot.y - state.y); };
            if (const auto spot = spots->second.find(static_cast<int16_t>(id)); spot != spots->second.end()) return apart(spot->second) > kApart;
            // A part the lot keeps no place for: as far from another part as
            // their definitions put them.
            if (def->fields[kPartSet] == 0 || def->fields[kSection] == 0xFFFF) return false;
            const int span = part_span(def->group, def->fields[kPartSet]);
            std::optional<bool> far;
            for (int other = std::max(1, id - span); other <= id + span; ++other) {
                const auto spot = spots->second.find(static_cast<int16_t>(other));
                const ObjectDefinition* part = spot == spots->second.end() ? nullptr : definition(static_cast<uint16_t>(other));
                if (!part || part->group != def->group || part->fields[kPartSet] != def->fields[kPartSet] || part->fields[kSection] == 0xFFFF) continue;
                const int a = def->fields[kSection], b = part->fields[kSection];
                const float between = std::hypot(static_cast<float>((a & 0xFF) - (b & 0xFF)), static_cast<float>((a >> 8) - (b >> 8)));
                if (apart(spot->second) <= between + kApart) return false;
                far = true;
            }
            return far.value_or(false);
        };
        for (const auto& [id, state] : states) {
            if (stale(id, state)) afresh.push_back(id);
        }
        for (const uint16_t id : afresh) states.erase(id);
        if (!afresh.empty()) log::info("Lot {}: {} saved states belong to objects since removed", lot.id, afresh.size());
    }
    // Which parts make up which multi-tile object, for scripts going round them.
    m_wholes.clear();
    {
        constexpr size_t kPartSet = 10, kSection = 11;
        const auto spots = m_lot_saved_spots.find(lot.id);
        std::vector<PlacedPart> parts;
        for (const auto& [id, guid] : object_guids(*lot.package)) {
            const ObjectDefinition* def = m_definitions.find(guid);
            if (!def || def->fields[kPartSet] == 0 || def->fields[kSection] == 0xFFFF) continue;
            PlacedPart part{static_cast<int16_t>(id), static_cast<uint64_t>(def->group) << 16 | def->fields[kPartSet], guid, def->fields[kSection]};
            // Only the lot's own places will do: a part it keeps none for (one
            // drawn with another) can have been left where it once stood.
            if (spots != m_lot_saved_spots.end()) {
                const auto spot = spots->second.find(part.id);
                if (spot != spots->second.end()) part.placed = true, part.x = spot->second.x, part.y = spot->second.y;
            }
            parts.push_back(part);
        }
        m_wholes = whole_objects(parts);
        std::unordered_map<int16_t, size_t> sizes;
        for (const auto& [id, whole] : m_wholes) ++sizes[whole];
        // One without all its parts is left to the ids, with the parts made up for it.
        std::unordered_set<int16_t> partial;
        for (const PlacedPart& part : parts) {
            size_t all = 0;
            for (const uint32_t guid : m_definitions.in_group(static_cast<uint32_t>(part.kind >> 16))) {
                const ObjectDefinition* def = m_definitions.find(guid);
                if (def && def->fields[kPartSet] == static_cast<uint16_t>(part.kind) && def->fields[kSection] != 0xFFFF) ++all;
            }
            if (sizes[m_wholes[part.id]] < all) partial.insert(m_wholes[part.id]);
        }
        std::erase_if(m_wholes, [&](const auto& part) { return partial.contains(part.second); });
        log::info("Lot {}: {} multi-tile objects whole, {} not", lot.id, sizes.size() - partial.size(), partial.size());
    }
    // Sims' person data: from the neighbourhood's Sim descriptions, updated
    // from the lot's own copy where it keeps one.
    const std::filesystem::path hood = lot.package->path().parent_path().parent_path();
    auto people = m_person_data.find(hood);
    const auto hood_file = hood / (hood.filename().string() + "_Neighborhood.package");
    const auto hood_package = DbpfPackage::open(hood_file, error);
    if (!hood_package) log::warn("No Sim descriptions for scripts: {}", error);
    if (people == m_person_data.end()) {
        std::unordered_map<uint32_t, std::vector<int16_t>> found;
        if (hood_package) found = load_person_data(*hood_package);
        people = m_person_data.emplace(hood, std::move(found)).first;
    }
    // Whom the lot's Sims know, for the Relationships panel.
    m_neighbor_ids.clear();
    if (hood_package) {
        m_neighbor_ids = load_neighbor_ids(*hood_package);
        m_vm.neighbor_ids.clear();
        for (const auto& [guid, n] : m_neighbor_ids) m_vm.neighbor_ids.push_back(static_cast<int16_t>(n));
        std::sort(m_vm.neighbor_ids.begin(), m_vm.neighbor_ids.end());
        // A Sim's own neighbor id (person data 31) is saved on its home lot,
        // not with the neighborhood's copy: a Sim away from home (shopping,
        // with its basket put away under that id) has it from here.
        constexpr size_t kNeighborId = 31;
        for (const auto& [guid, n] : m_neighbor_ids) {
            if (auto p = people->second.find(guid); p != people->second.end() && p->second.size() > kNeighborId) p->second[kNeighborId] = static_cast<int16_t>(n);
        }
        if (m_relationships_of != hood) {
            m_relationships = load_relationships(*hood_package);
            m_relationships_of = hood;
        }
    }
    m_vm.community_lot_count = [this] {
        return static_cast<int>(std::count_if(m_lots.begin(), m_lots.end(), [](const LotRecord& l) { return l.community; }));
    };
    m_vm.lot_zoning = [this] {
        std::vector<std::pair<int16_t, int16_t>> lots;
        for (const LotRecord& l : m_lots) lots.emplace_back(static_cast<int16_t>(l.id), static_cast<int16_t>(l.community ? 1 : 0));
        return lots;
    };
    m_vm.master_guid = [this](const VmObject& o) { return master_guid(o.private_group, o.definition[10]); };
    m_vm.lot_transition = [this](int16_t sim, int16_t) {
        if (m_selected < 0) return false;
        m_trip_leaving = sim;
        return true;
    };
    m_vm.neighbor_relationship = [this](int16_t from, int16_t to, int var) -> std::optional<int16_t> {
        const auto rels = m_relationships.find(static_cast<uint16_t>(from));
        if (rels == m_relationships.end()) return std::nullopt;
        for (const auto& [other, r] : rels->second) {
            if (other != static_cast<uint16_t>(to)) continue;
            switch (var) {
            case 0: return static_cast<int16_t>(r.daily);
            case 1: return static_cast<int16_t>(r.flags & 0xFFFF);
            case 2: return static_cast<int16_t>(r.lifetime);
            case 3: return static_cast<int16_t>(r.family);
            default: return 0;
            }
        }
        return std::nullopt;
    };
    m_vm.set_neighbor_relationship = [this](int16_t from, int16_t to, int var, int16_t value) {
        auto& all = m_relationships[static_cast<uint16_t>(from)];
        auto found = std::find_if(all.begin(), all.end(), [&](const auto& r) { return r.first == static_cast<uint16_t>(to); });
        if (found == all.end()) found = all.insert(all.end(), {static_cast<uint16_t>(to), Relationship{}});
        Relationship& r = found->second;
        const Relationship before = r;
        switch (var) {
        case 0: r.daily = value; break;
        case 1: r.flags = (r.flags & ~0xFFFFu) | static_cast<uint16_t>(value); break;
        case 2: r.lifetime = value; break;
        case 3: r.family = value; break;
        default: return;
        }
        if (r.daily != before.daily || r.flags != before.flags || r.lifetime != before.lifetime || r.family != before.family) {
            log::debug("Relationship of neighbor {} to {}: {}/{}, state {:X}", from, to, r.daily, r.lifetime, r.flags);
        }
    };
    m_vm.neighbor_data = [this, people](int16_t neighbor, int index, bool person_data) -> std::optional<int16_t> {
        uint32_t guid = 0;
        for (const auto& [g, n] : m_neighbor_ids) {
            if (n == static_cast<uint16_t>(neighbor)) guid = g;
        }
        constexpr int kLot = 6;
        if (!guid) return !person_data && index == kLot ? std::optional<int16_t>(0) : std::nullopt; // no one lives nowhere
        // On this lot: its own running copy; else the neighborhood's record.
        const VmObject* here = nullptr;
        for (const auto& [id, o] : m_vm_objects) {
            if (o.person && o.guid == guid) here = &o;
        }
        const std::vector<int16_t>* pd = here ? &here->person_data : nullptr;
        if (!pd) {
            if (auto it = people->second.find(guid); it != people->second.end()) pd = &it->second;
        }
        auto entry = [&](size_t i) -> std::optional<int16_t> {
            if (!pd || i >= pd->size()) return std::nullopt;
            return (*pd)[i];
        };
        if (person_data) return index >= 0 ? entry(static_cast<size_t>(index)) : std::nullopt;
        constexpr size_t kAge = 58, kFamily = 61;
        switch (index) {
        case 0: return here ? here->id : int16_t{0};
        case 1: {
            const auto family = entry(kFamily);
            const auto lot_family = m_vm.globals.find(9);
            if (!family || lot_family == m_vm.globals.end()) return std::nullopt;
            return static_cast<int16_t>(*family == lot_family->second ? 1 : 0);
        }
        case 2: return entry(kAge);
        case kLot: {
            // The lot its family lives on: this one (global 10) or not. (A
            // parent the neighborhood keeps only a name of lives nowhere.)
            const auto family = entry(kFamily);
            const auto lot_family = m_vm.globals.find(9), lot = m_vm.globals.find(10);
            if (lot_family == m_vm.globals.end() || lot == m_vm.globals.end()) return std::nullopt;
            if (!family) return int16_t{0};
            return *family == lot_family->second ? lot->second : int16_t{0};
        }
        case 9: {
            // The family's friends, whom jobs ask for: everyone outside it
            // that anyone in it is friends with.
            const auto family = entry(kFamily);
            if (!family || *family == 0) return int16_t{0};
            const auto kin = [&](uint32_t g) {
                const auto it = people->second.find(g);
                return it != people->second.end() && it->second.size() > kFamily && it->second[kFamily] == *family;
            };
            std::set<uint16_t> members, friends;
            for (const auto& [g, n] : m_neighbor_ids) {
                if (g == guid || kin(g)) members.insert(n);
            }
            constexpr uint32_t kFriends = 0x30; // friends or best friends
            for (const uint16_t member : members) {
                const auto rels = m_relationships.find(member);
                if (rels == m_relationships.end()) continue;
                for (const auto& [to, r] : rels->second) {
                    if ((r.flags & kFriends) && !members.contains(to)) friends.insert(to);
                }
            }
            return static_cast<int16_t>(friends.size());
        }
        default: return std::nullopt;
        }
    };
    m_hood_characters = characters_by_guid(hood / "Characters");
    m_neighbor_templates.clear();
    m_vm.neighbor_guids = [this](int16_t neighbor) -> std::optional<std::pair<uint32_t, uint32_t>> {
        for (const auto& [g, n] : m_neighbor_ids) {
            if (n != static_cast<uint16_t>(neighbor)) continue;
            // From the Sim's own character file: every character's definition
            // has the same key, so the index holds only one of them.
            auto [it, fresh] = m_neighbor_templates.try_emplace(g, 0);
            if (fresh) {
                if (auto c = m_hood_characters.find(g); c != m_hood_characters.end()) {
                    std::string error;
                    if (auto package = DbpfPackage::open(c->second, error)) {
                        for (const auto& e : package->entries()) {
                            if (e.key.type != type_ids::ObjectDefinition) continue;
                            constexpr size_t kTemplate = 64 + 29 * 2;
                            if (auto d = package->read(e, error); d && d->size() >= kTemplate + 4) {
                                it->second = static_cast<uint32_t>((*d)[kTemplate] | (*d)[kTemplate + 1] << 8 | (*d)[kTemplate + 2] << 16) |
                                             static_cast<uint32_t>((*d)[kTemplate + 3]) << 24;
                            }
                            break;
                        }
                    }
                }
            }
            return std::pair{g, it->second};
        }
        return std::nullopt;
    };
    // Who is whose parent, child, brother or sister and spouse, for the family tree.
    m_family_graph = hood_package ? build_family_graph(load_family_ties(*hood_package), m_neighbor_ids, people->second, m_hood_characters)
                                  : FamilyGraph{};
    // The family's money, for the control panel.
    m_lot_funds = hood_package ? family_funds(*hood_package, static_cast<uint32_t>(lot.id)) : std::nullopt;
    m_lot_family = hood_package ? family_on_lot(*hood_package, static_cast<uint32_t>(lot.id)) : std::nullopt;
    // Visiting a community lot: it's the visiting family's money and record.
    if (m_trip && m_trip->at == lot.id) {
        m_lot_funds = m_trip->funds;
        m_lot_family = m_trip->family;
    }
    {
        // The neighborhood's number, from its folder's name ("N001").
        const std::string name = hood.filename().string();
        int n = 0;
        for (char c : name) {
            if (c >= '0' && c <= '9') n = n * 10 + (c - '0');
        }
        m_hood_number = static_cast<int16_t>(n > 0 && n < 32768 ? n : 1);
    }
    if (m_lot_states.contains(lot.id)) {
        set_up_script_hooks();
        restore_lot_state(lot);
        return;
    }
    std::unordered_map<int16_t, std::array<float, 16>> motives;
    size_t defined = 0, sims = 0;
    m_vm.object_ids.clear();
    // Visitors saved on a family's lot were sent home as it opened: scripts
    // don't find them either. (Don Lothario was offered for a toast at the
    // Goths', and couldn't be asked over: he was "already here".)
    const auto went_home = [&](uint32_t guid) {
        return !lot.household.empty() && people->second.contains(guid) && std::ranges::find(lot.household, guid) == lot.household.end();
    };
    for (const auto& [id, state] : states) {
        if (!state.guid) continue; // a record of an object no longer on the lot
        if (went_home(state.guid)) continue;
        VmObject o;
        if (auto p = people->second.find(state.guid); p != people->second.end()) {
            o.person = true;
            o.person_data = p->second;
            std::array<float, 16> m{};
            if (update_person_data_from_lot(*lot.package, id, o.person_data, &m)) {
                motives[static_cast<int16_t>(id)] = m;
                o.motives = m;
                o.motives_known = true;
            }
            ++sims;
        }
        o.id = static_cast<int16_t>(id);
        o.guid = state.guid;
        if (const ObjectDefinition* def = m_definitions.find(state.guid)) {
            o.definition = def->fields;
            o.private_group = def->group;
            o.semi_group = m_behaviors.semi_global_group(def->group);
            o.definition_instance = def->instance;
            ++defined;
        }
        // A Sim's own definition lives in its character file; scripts read
        // its type from it (2: a person), so that much is filled in.
        if (o.person && o.definition[9] == 0) o.definition[9] = 2;
        if (o.person && !o.semi_group) o.semi_group = group_hash("PersonGlobals"); // as its character file names: a script can ask it to walk away
        o.attributes = state.attributes;
        o.semi_attributes = state.semi_attributes;
        o.data = state.data;
        if (o.person) number_person(o);
        // Some were saved by an older version of themselves, with less than
        // their scripts use now (a toilet stall's 8 attributes of 20, a park
        // bench's or bath's one place to sit): what those kept was lost.
        else if (const ObjectDefinition* def = m_definitions.find(state.guid)) room_for_scripts(o, *def);
        m_vm.object_ids.push_back(o.id);
        m_vm_objects.emplace(o.id, std::move(o));
    }
    // Some of the shipped lots list a household's Sim in their object
    // manager, with its running state (PERS), but saved no object state for
    // it (Mortimer Goth, Darren Dreamer, Vidcund Curious, Ripp and Buck
    // Grunt, and four Capps and Monties). The game still has them on the lot,
    // so they're made from their Sim descriptions like the others.
    size_t stateless = 0;
    for (const auto& [id, guid] : object_guids(*lot.package)) {
        if (states.contains(id) || m_vm_objects.contains(static_cast<int16_t>(id))) continue;
        const auto p = people->second.find(guid);
        if (p == people->second.end() || went_home(guid)) continue;
        VmObject o;
        o.id = static_cast<int16_t>(id);
        o.guid = guid;
        o.person = true;
        o.person_data = p->second;
        std::array<float, 16> m{};
        if (update_person_data_from_lot(*lot.package, id, o.person_data, &m)) {
            motives[o.id] = m;
            o.motives = m;
            o.motives_known = true;
        }
        if (const ObjectDefinition* def = m_definitions.find(guid)) {
            o.definition = def->fields;
            o.private_group = def->group;
            o.semi_group = m_behaviors.semi_global_group(def->group);
            o.definition_instance = def->instance;
            ++defined;
        }
        if (o.definition[9] == 0) o.definition[9] = 2;
        if (!o.semi_group) o.semi_group = group_hash("PersonGlobals"); // as its character file names: a script can ask it to walk away
        // The same number of object data fields as the lot's other objects.
        for (const auto& [other, s] : states) {
            o.data.assign(s.data.size(), 0);
            break;
        }
        start_object_data(o);
        number_person(o);
        m_vm.object_ids.push_back(o.id);
        m_vm_objects.emplace(o.id, std::move(o));
        ++sims;
        ++stateless;
    }
    if (stateless) log::info("Lot {}: {} Sims without a saved object state made from their descriptions", lot.id, stateless);
    // Objects on show that the lot saved no state for (the double bed in
    // the Goths' house, all its parts): the game has them, so they're made
    // here with their parts, and set up by their own Init before the lot is
    // played (start_live_mode). Without one, no interaction with them ran.
    {
        const auto guids = object_guids(*lot.package);
        std::vector<std::pair<uint16_t, uint32_t>> unsaved;
        for (const uint16_t id : afresh) unsaved.push_back({id, guids.at(id)});
        for (const Pickable& p : m_lot_pickables[lot.id]) {
            const auto g = guids.find(p.object_id);
            if (g == guids.end() || states.contains(p.object_id) || m_vm_objects.contains(static_cast<int16_t>(p.object_id))) continue;
            const ObjectDefinition* def = m_definitions.find(g->second);
            if (!def) continue;
            // A part of an object whose other parts were saved (a single
            // bed's foot) is left to the parts made up for scripts below.
            bool part_saved = false;
            for (const auto& [id, o] : m_vm_objects) {
                part_saved = part_saved || (def->fields[10] != 0 && !o.person && o.private_group == def->group &&
                                               o.definition[10] == def->fields[10] && std::abs(id - p.object_id) <= part_span(def->group, def->fields[10]));
            }
            if (part_saved) continue;
            unsaved.push_back(*g);
            // Its other parts: the same group and part set, close by in id
            // to it or to one of them (a wedding arch's three have 163, 167
            // and 168), one for each place in it.
            if (def->fields[10] == 0) continue;
            const int span = part_span(def->group, def->fields[10]);
            std::vector<uint16_t> together{p.object_id};
            std::set<uint16_t> places{def->fields[11]};
            for (size_t k = 0; k < together.size(); ++k) {
                for (int near = 1; near <= span; ++near) {
                    for (const int id : {together[k] - near, together[k] + near}) {
                        const auto other = id > 0 ? guids.find(static_cast<uint16_t>(id)) : guids.end();
                        const ObjectDefinition* part = other == guids.end() || states.contains(other->first) ? nullptr : m_definitions.find(other->second);
                        if (!part || part->group != def->group || part->fields[10] != def->fields[10] || !places.insert(part->fields[11]).second) continue;
                        together.push_back(other->first);
                        m_drawn_parts[static_cast<int16_t>(other->first)] = static_cast<int16_t>(p.object_id);
                        unsaved.push_back(*other);
                    }
                }
            }
        }
        constexpr size_t kObjectVersion = 58, kObjectId = 11, kLeadTile = 19, kSlotCount = 0x43;
        size_t made_up = 0;
        for (const auto& [id, guid] : unsaved) {
            if (m_vm_objects.contains(static_cast<int16_t>(id))) continue;
            const ObjectDefinition* def = m_definitions.find(guid);
            VmObject o;
            o.id = static_cast<int16_t>(id);
            o.guid = guid;
            o.definition = def->fields;
            o.private_group = def->group;
            o.semi_group = m_behaviors.semi_global_group(def->group);
            o.definition_instance = def->instance;
            o.data.assign(states.empty() ? 0x72 : states.begin()->second.data.size(), 0);
            start_object_data(o);
            o.data[kObjectId] = o.id;
            // Its lead tile is itself, as the game saves every object (each
            // part of a multi-tile one too). A bath's interaction runs on the
            // object in it: 0 here, so the tub's bathing routine was looked
            // for on no object, and the bath ended as the Sim got in.
            o.data[kLeadTile] = o.id;
            o.data[kSlotCount] = static_cast<int16_t>(m_behaviors.slots(def->group, def->fields[20], 0).size());
            o.data[kObjectVersion] = -1; // older than any definition: set up by its Init
            // A part's section (attributes 1 and 2), where its definition puts
            // it, as for the parts made up below: scripts go round the parts
            // looking for one by it.
            constexpr size_t kAttributeCount = 58, kSection = 11;
            o.attributes.assign(std::max<size_t>(3, def->fields[kAttributeCount]), 0);
            if (def->fields[10] != 0 && def->fields[kSection] != 0xFFFF) {
                o.attributes[1] = static_cast<int16_t>(def->fields[kSection] & 0xFF);
                o.attributes[2] = static_cast<int16_t>(def->fields[kSection] >> 8);
            }
            m_vm.object_ids.push_back(o.id);
            m_vm_objects.emplace(o.id, std::move(o));
            ++made_up;
        }
        if (made_up) log::info("Lot {}: {} objects on show without a saved state made for scripts", lot.id, made_up);
    }
    std::sort(m_vm.object_ids.begin(), m_vm.object_ids.end());
    // What's in whose slots, from each thing's saved container (2) and slot (3).
    for (auto& [id, o] : m_vm_objects) {
        if (o.data.size() < 4 || o.data[2] <= 0 || o.data[3] < 0 || o.data[3] > 64) continue;
        auto c = m_vm_objects.find(o.data[2]);
        if (c == m_vm_objects.end()) continue;
        auto& in = c->second.slot_contents;
        if (in.size() <= static_cast<size_t>(o.data[3])) in.resize(static_cast<size_t>(o.data[3]) + 1, 0);
        in[static_cast<size_t>(o.data[3])] = id;
        o.container = o.data[2];
        o.container_slot = o.data[3];
    }
    // A multi-tile object saved with only one of its parts (single beds keep
    // just their head): its other parts are made up for the scripts, which
    // go round the parts looking for one by its section. Each part's section
    // (attributes 1 and 2) is where its definition puts it (x, y in its part
    // number), as the part's set-up script would have made it.
    m_virtual_parts.clear();
    std::vector<VmObject> made;
    int16_t next_id = 30000;
    for (auto& [id, o] : m_vm_objects) {
        if (o.person || !o.private_group || o.definition[10] == 0 || o.definition[11] == 0xFFFF) continue;
        bool alone = true;
        for (const auto& [other, p] : m_vm_objects) {
            alone = alone && (other == id || p.private_group != o.private_group || p.definition[10] != o.definition[10] ||
                                 std::abs(other - id) > part_span(o.private_group, o.definition[10]));
        }
        if (!alone) continue;
        auto section = [](VmObject& part) {
            const uint16_t at = part.definition[11];
            if (part.attributes.size() < 3) part.attributes.resize(3, 0);
            if (part.attributes[1] != 0 || part.attributes[2] != 0) return;
            part.attributes[1] = static_cast<int16_t>(at & 0xFF);
            part.attributes[2] = static_cast<int16_t>(at >> 8);
        };
        section(o);
        for (const uint32_t guid : m_definitions.in_group(o.private_group)) {
            const ObjectDefinition* def = m_definitions.find(guid);
            if (!def || guid == o.guid || def->fields[10] != o.definition[10] || def->fields[11] == 0xFFFF) continue;
            while (m_vm_objects.count(next_id)) --next_id;
            VmObject part = o;
            part.id = next_id--;
            part.guid = guid;
            part.definition = def->fields;
            part.definition_instance = def->instance;
            part.attributes.assign(o.attributes.size(), 0);
            section(part);
            if (part.data.size() > 19) part.data[11] = part.data[19] = part.id;
            part.part_of = id;
            m_virtual_parts[part.id] = id;
            made.push_back(std::move(part));
        }
    }
    for (VmObject& part : made) {
        m_vm.object_ids.insert(std::upper_bound(m_vm.object_ids.begin(), m_vm.object_ids.end(), part.id), part.id);
        const int16_t part_id = part.id;
        m_vm_objects.emplace(part_id, std::move(part));
    }
    if (!made.empty()) log::debug("Lot {}: {} parts of multi-tile objects made up for scripts", lot.id, made.size());
    // An object's direction (data 1) is the way the lot stands it, as the
    // game keeps it, not the saved value, which can be another: the Goths'
    // dining table was saved facing one way and stood the other, and the
    // script that works out which side of it a chair is on (and so where a
    // plate goes) put the plate across the table from the Sim.
    {
        constexpr size_t kDirection = 1;
        constexpr float kEighth = 0.7853982f, kQuarter = 1.5707963f;
        size_t turned = 0;
        for (auto& [id, o] : m_vm_objects) {
            if (o.person || o.data.size() <= kDirection) continue;
            const auto d = drawn_part(id, lot.id);
            if (!d) continue;
            // Eighths clockwise from north (-x here; east is +y), as Get Direction To counts them.
            const float yaw = std::atan2(d->pickable->local.m[1], d->pickable->local.m[0]);
            const auto eighths = static_cast<int16_t>(((std::lround((kQuarter - yaw) / kEighth) % 8) + 8) % 8);
            if (o.data[kDirection] != eighths) ++turned;
            o.data[kDirection] = eighths;
        }
        if (turned) log::debug("Lot {}: {} objects saved facing another way than they stand", lot.id, turned);
        for (const int16_t id : m_vm.object_ids) {
            if (const auto o = m_vm_objects.find(id); o != m_vm_objects.end() && !o->second.person && o->second.container) face_as_drawn(id);
        }
    }
    forget_script_objects();
    m_script_objects.clear();
    m_vm.relationships.clear();
    set_up_script_hooks();
    // Only the household's own Sims can be picked: the members of the family
    // living on the lot (its family record), whatever else was saved about
    // them. A lot without one goes by person type (0 the household's own).
    for (Walker& w : m_walkers) {
        auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (!lot.household.empty()) {
            w.household = o != m_vm_objects.end() &&
                std::find(lot.household.begin(), lot.household.end(), o->second.guid) != lot.household.end();
        } else {
            w.household = o != m_vm_objects.end() &&
                (!o->second.person || o->second.person_data.size() <= 32 || o->second.person_data[32] == 0);
        }
        if (auto m = motives.find(static_cast<int16_t>(w.object_id)); m != motives.end()) {
            w.motives = m->second;
            w.motives_known = true;
        }
        // Saved in a seat, a Sim starts here on its feet beside it: up from
        // the seat for the scripts too. Left in it, a Sim turned on a stereo
        // or a TV the way it does from a sofa, standing in front of it.
        if (o != m_vm_objects.end() && !w.seated_in && o->second.data.size() > 3 && o->second.data[2] > 0) {
            m_vm.got_up(o->first, o->second.data[2]);
            m_vm.contain(o->first, 0, -1);
        }
    }
    log::info("Lot {}: {} objects for scripts ({} with a definition, {} Sims)", lot.id, m_vm_objects.size(), defined, sims);
}

NeighborhoodView::HudInfo NeighborhoodView::hud_info() const
{
    HudInfo h;
    h.clock = m_clock.panel_text();
    h.speed = m_clock.speed();
    h.funds = m_lot_funds;
    h.roofs = m_roofs_shown;
    h.wall_mode = static_cast<int>(m_lot_intro ? m_intro_wall_mode : m_wall_mode);
    for (size_t i = 0; i < m_walkers.size(); ++i) {
        const Walker& w = m_walkers[i];
        if (!w.household) continue;
        const MovingSim* moved = w.character.empty() ? resident_sim(w) : nullptr;
        if (w.character.empty() && !(moved && moved->portrait)) continue;
        h.family.push_back({moved ? resident_key(w) : w.character, w.motives_known ? w.motives[3] : 0.0f,
            static_cast<int>(i) == m_selected_sim, static_cast<int>(i), moved ? moved->portrait : nullptr});
    }
    if (m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size()) {
        const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
        h.sim = true;
        h.character = w.character;
        if (const MovingSim* moved = w.character.empty() ? resident_sim(w) : nullptr; moved && moved->portrait) {
            h.character = resident_key(w);
            h.portrait = moved->portrait;
        }
        h.motives = w.motives;
        h.motives_known = w.motives_known;
        h.queue = action_queue(w);
        if (auto sim = m_animated_sims.find(w.model); sim != m_animated_sims.end()) h.age = sim->second.rig.age;
        const auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (o != m_vm_objects.end() && o->second.person_data.size() > 46) h.aspiration = o->second.person_data[46];
        // The needs an interaction is changing, until they reach its limit.
        if (o != m_vm_objects.end()) {
            for (size_t m = 0; m < h.motive_rates.size(); ++m) {
                const VmObject::MotiveChange& c = o->second.motive_changes[m];
                const float v = h.motives[m];
                if (c.active && !((c.per_hour > 0 && v >= c.limit) || (c.per_hour < 0 && v <= c.limit))) h.motive_rates[m] = c.per_hour;
            }
        }
        if (o != m_vm_objects.end()) {
            const std::vector<int16_t>& pd = o->second.person_data;
            h.person_data = pd;
            // The job: its career object's GUID in two halves, and the level.
            if (pd.size() > 90) {
                const uint32_t career = static_cast<uint32_t>(static_cast<uint16_t>(pd[90])) << 16 | static_cast<uint16_t>(pd[89]);
                if (career && pd[57] > 0) h.job = job(career, pd[57], pd.size() > 65 && pd[65] == 1);
            }
            // Whom they know: everyone with a relationship record, best liked first.
            std::set<uint32_t> household;
            for (const Walker& other : m_walkers) {
                if (!other.household) continue;
                if (auto oo = m_vm_objects.find(static_cast<int16_t>(other.object_id)); oo != m_vm_objects.end()) household.insert(oo->second.guid);
            }
            std::unordered_map<uint16_t, uint32_t> guids;
            for (const auto& [guid, id] : m_neighbor_ids) guids[id] = guid;
            const auto me = m_neighbor_ids.find(o->second.guid);
            const auto rels = me == m_neighbor_ids.end() ? m_relationships.end() : m_relationships.find(me->second);
            if (rels != m_relationships.end()) {
                for (const auto& [to, r] : rels->second) {
                    const auto g = guids.find(to);
                    if (g == guids.end() || g->second == o->second.guid) continue;
                    const auto file = m_hood_characters.find(g->second);
                    if (file == m_hood_characters.end()) continue;
                    h.relations.push_back({file->second, r.daily, r.lifetime, r.flags, household.contains(g->second), r.family});
                }
                std::stable_sort(h.relations.begin(), h.relations.end(), [](const HudInfo::Relation& a, const HudInfo::Relation& b) {
                    return a.lifetime + a.daily > b.lifetime + b.daily;
                });
            }
            fill_hud_wants(h, o->second);
        }
    }
    return h;
}

std::optional<NeighborhoodView::HudInfo::Job> NeighborhoodView::job(uint32_t career, int level, bool female) const
{
    const uint64_t key = static_cast<uint64_t>(career) << 9 | static_cast<uint64_t>(level & 0xFF) << 1 | (female ? 1 : 0);
    if (auto it = m_jobs.find(key); it != m_jobs.end()) return it->second;
    std::optional<HudInfo::Job> out;
    // A career is an object (JobData) whose group holds its titles (STR# 0x93:
    // "Unemployed", then a title and its description per level, the men's then
    // the women's) and its tuning (BCONs, one value per level).
    if (const ObjectDefinition* def = const_cast<ObjectDefinitions&>(m_definitions).find(career)) {
        std::string error;
        auto table = [&](uint32_t instance) {
            auto data = m_resources.read(ResourceKey{type_ids::BehaviorConstants, def->group, instance, 0}, error);
            auto bcon = data ? BehaviorConstants::parse(*data, error) : std::nullopt;
            return bcon ? bcon->values : std::vector<int16_t>{};
        };
        auto constants = [&](uint32_t instance) -> int {
            const auto values = table(instance);
            return level >= 0 && static_cast<size_t>(level) < values.size() ? values[static_cast<size_t>(level)] : 0;
        };
        HudInfo::Job j;
        j.level = level;
        // The wages table has a value per level, and one for no job.
        const size_t levels = std::max<size_t>(table(0x1000).size(), 1) - 1;
        if (auto data = m_resources.read(ResourceKey{type_ids::TextList, def->group, 0x93, 0}, error)) {
            if (auto titles = StringTable::parse(*data, error)) {
                const size_t men = static_cast<size_t>(level) * 2 - 1;
                const bool women_too = levels > 0 && titles->count() >= 1 + 4 * levels;
                j.title = titles->get(female && women_too ? men + 2 * levels : men).value_or("");
            }
        }
        j.salary = constants(0x1000);
        j.start_hour = constants(0x1001);
        j.hours = constants(0x1002);
        j.work_days = constants(0x101A);
        out = j;
    }
    m_jobs[key] = out;
    return out;
}

void NeighborhoodView::hud_command(HudCommand command, int sim)
{
    if (command == HudCommand::CancelAction) {
        if (sim >= 0) cancel_action(static_cast<size_t>(sim));
        return;
    }
    if (command == HudCommand::SelectSim) {
        if (sim >= 0 && static_cast<size_t>(sim) < m_walkers.size() && m_walkers[static_cast<size_t>(sim)].household) {
            // As in the game, clicking the picked Sim's portrait again brings the camera to them.
            if (sim == m_selected_sim) center_on_sim();
            select_sim(sim);
        }
        return;
    }
    switch (command) {
    case HudCommand::Pause: m_clock.set_speed(m_clock.speed() == 0 ? 1 : 0); break;
    // The Terrain panel's brush sizes, for terrain paints.
    case HudCommand::BrushSmall: m_brush_radius = lot_edit::kPaintRadius / 2; break;
    case HudCommand::BrushMedium: m_brush_radius = lot_edit::kPaintRadius; break;
    case HudCommand::BrushLarge: m_brush_radius = lot_edit::kPaintRadius * 2; break;
    case HudCommand::Speed1: m_clock.set_speed(1); break;
    case HudCommand::Speed2: m_clock.set_speed(2); break;
    case HudCommand::Speed3: m_clock.set_speed(3); break;
    case HudCommand::RotateLeft: m_rig.rotate_quarter(-1); break;
    case HudCommand::RotateRight: m_rig.rotate_quarter(1); break;
    case HudCommand::ZoomIn: m_rig.zoom(2); break;
    case HudCommand::ZoomOut: m_rig.zoom(-2); break;
    case HudCommand::WallsDown: set_wall_mode(WallMode::Down); break;
    case HudCommand::WallsCutaway: set_wall_mode(WallMode::Cutaway); break;
    case HudCommand::WallsUp: set_wall_mode(WallMode::Up); break;
    case HudCommand::Roof: set_wall_mode(WallMode::Roof); break;
    case HudCommand::FloorUp: set_view_level(m_view_level + 1); break;
    case HudCommand::FloorDown: set_view_level(m_view_level - 1); break;
    case HudCommand::SelectSim: break;
    case HudCommand::CancelAction: break;
    }
}

void NeighborhoodView::set_script_globals()
{
    // Numbering from the game's own global labels.
    const int minutes = static_cast<int>(m_clock.minutes()), hour = minutes / 60;
    const int time_of_day = hour >= 7 && hour < 18 ? 0 : hour >= 18 && hour < 21 ? 1 : hour >= 5 && hour < 7 ? 3 : 2;
    auto& g = m_vm.globals;
    g[0] = static_cast<int16_t>(hour);
    g[1] = 1;                       // day of month (the calendar isn't kept yet)
    g[4] = static_cast<int16_t>(time_of_day);
    g[5] = static_cast<int16_t>(minutes % 60);
    g[6] = 0;                       // second
    g[7] = 1;                       // month
    g[8] = 1;                       // year
    g[16] = static_cast<int16_t>(m_clock.speed());
    g[17] = m_clock.speed() == 0 ? 1 : 0;
    g[19] = 0;                      // live mode
    g[22] = 1;                      // the lot has a house
    g[24] = 1;                      // SKU: the first edition the game's own SKU constants list (not the Thai one)
    g[30] = 1;                      // free will on
    g[34] = static_cast<int16_t>(m_clock.day() % 7 + 1); // day of week
    g[37] = 0;                      // no utility is shut off
    // Lot zoning: 0 a home, 1 a community lot (shops check they're on one).
    g[41] = static_cast<int16_t>(m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].community ? 1 : 0);
    g[42] = 1;                      // aging on
    g[9] = static_cast<int16_t>(m_lot_family.value_or(0)); // current family
    if (m_lot_funds) {
        g[13] = static_cast<int16_t>(*m_lot_funds % 10000); // budget, in two halves
        g[14] = static_cast<int16_t>(std::min<int64_t>(*m_lot_funds / 10000, 32767));
    }
    g[15] = 1;                      // current language: English (US)
    g[28] = static_cast<int16_t>(m_clock.day()); // days running
    g[40] = m_hood_number;          // current neighborhood
    g.try_emplace(51, 0);           // object error flags (scripts set and clear them)
    if (m_selected >= 0) g[10] = static_cast<int16_t>(m_lots[static_cast<size_t>(m_selected)].id);
    if (m_selected_sim >= 0) g[3] = static_cast<int16_t>(m_walkers[static_cast<size_t>(m_selected_sim)].object_id);
}

void NeighborhoodView::note_bounds(int id, const Model& model)
{
    if (id < 0) return;
    std::array<float, 6> b{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f};
    for (const ModelMesh& mesh : model.meshes) {
        const auto& mt = mesh.material;
        const bool dark = mt.diffuse[0] < 0.05f && mt.diffuse[1] < 0.05f && mt.diffuse[2] < 0.05f;
        std::string part = mesh.part;
        for (char& c : part) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (mt.night_only || part.find("shadow") != std::string::npos || (mt.blend != ModelMaterial::Blend::None && dark)) continue;
        for (uint32_t i : mesh.indices) {
            const float* v = &mesh.vertices[static_cast<size_t>(i) * 8];
            for (int a = 0; a < 3; ++a) {
                b[a] = std::min(b[a], v[a]);
                b[a + 3] = std::max(b[a + 3], v[a]);
            }
        }
    }
    if (b[0] <= b[3]) m_model_bounds[id] = b;
}

void NeighborhoodView::update_script_lights(double dt)
{
    // Lamps told to go on or off do, whatever the hour; one left to itself
    // ("Auto-Lights") comes on at night as the others do. (Both are kept in
    // what the lamps share: 1 whether it was told, 2 whether it's on.)
    constexpr uint32_t kLampGroup = 0x7F60C397;
    constexpr size_t kTold = 1, kOn = 2;
    constexpr int16_t kStateOn = 2; // "Lamp On/Off States"
    if (m_selected < 0) return;
    for (const auto& [id, o] : m_vm_objects) {
        if (o.semi_group != kLampGroup || o.semi_attributes.size() <= kOn) continue;
        const float level = o.semi_attributes[kOn] == kStateOn ? 1.0f : 0.0f;
        if (o.semi_attributes[kTold] != 0) m_script_lights.try_emplace(id, ScriptLight{level, level, 0});
    }
    for (auto it = m_script_lights.begin(); it != m_script_lights.end();) {
        const auto o = m_vm_objects.find(it->first);
        const Pickable* p = pickable_of(it->first);
        ScriptLight& light = it->second;
        const float step = light.per_second * static_cast<float>(dt);
        light.level += std::clamp(light.goal - light.level, -step, step);
        const bool lamp = o != m_vm_objects.end() && o->second.semi_group == kLampGroup;
        const bool by_itself = lamp && (o->second.semi_attributes.size() <= kTold || o->second.semi_attributes[kTold] == 0);
        if (p && m_lot_contents_start + p->offset < m_instances.size()) m_instances[m_lot_contents_start + p->offset].lamp = by_itself ? -1.0f : light.level;
        if (o == m_vm_objects.end() || by_itself) it = m_script_lights.erase(it);
        else ++it;
    }
}

std::vector<gfx::PointLight> NeighborhoodView::scene_lamps() const
{
    std::vector<gfx::PointLight> out;
    if (m_lighting.night <= 0.01f) return out;
    for (size_t i = 0; i < m_instances.size(); ++i) {
        const gfx::ModelInstance& inst = m_instances[i];
        // A wall lamp hidden with its cut wall still lights the room.
        const bool cut = m_lot_contents_start != 0 && i >= m_lot_contents_start && i - m_lot_contents_start < m_cut_hidden.size() &&
                         m_cut_hidden[i - m_lot_contents_start];
        if (!inst.visible && !cut) continue;
        auto it = m_glow_points.find(inst.model);
        if (it == m_glow_points.end()) continue;
        if (inst.lamp >= 0 && inst.lamp < 0.01f) continue; // switched off
        const float bright = inst.lamp < 0 ? 1.0f : inst.lamp;
        for (const gfx::PointLight& p : it->second) out.push_back({inst.world.project(p.position), p.radius, p.strength * bright});
    }
    for (size_t i = 0; i < m_previews.size(); ++i) {
        if (preview_shown(i)) out.insert(out.end(), m_previews[i].lamps.begin(), m_previews[i].lamps.end());
    }
    return out;
}

const std::unordered_map<uint32_t, std::filesystem::path>& NeighborhoodView::characters_by_guid(const std::filesystem::path& folder)
{
    auto it = m_characters_by_guid.find(folder);
    if (it == m_characters_by_guid.end()) {
        it = m_characters_by_guid.emplace(folder, character_files_by_guid(folder)).first;
        log::info("Characters: {} Sims in {}", it->second.size(), folder.parent_path().filename().string());
    }
    return it->second;
}

int NeighborhoodView::sim_model_id(const std::filesystem::path& character_file, uint32_t outfit, uint32_t uniform)
{
    const std::string key = "sim:" + character_file.generic_string() + (outfit == 1 && !uniform ? "" : std::format("#{}", outfit)) +
        (uniform ? std::format("@{:08X}", uniform) : "");
    if (auto it = m_model_ids.find(key); it != m_model_ids.end()) return it->second;
    std::string error;
    SimBuilder::Stats stats;
    int id = -1;
    SimRig rig;
    if (auto model = m_sim_builder.build(character_file, error, &stats, &rig, outfit, uniform)) {
        id = m_model_renderer.add(*model);
        m_model_renderer.set_sim(id);
        if (id >= 0 && !rig.skeleton.bones.empty()) {
            if (auto anim = animation(rig.idle_animation()); anim && anim->duration_ticks > 0) {
                AnimatedSim& sim = m_animated_sims[id];
                sim.model = *model;
                sim.rig = std::move(rig);
                sim.animation = std::move(anim);
                sim.phase = static_cast<float>(id % 7) * 0.53f;
                sim.height = 0;
                for (const ModelMesh& mesh : model->meshes) {
                    for (size_t v = 2; v < mesh.vertices.size(); v += 8) sim.height = std::max(sim.height, mesh.vertices[v]);
                }
                if (sim.height < 0.3f) sim.height = 1.7f;
                if (auto walk = animation(sim.rig.walk_animation()); walk && walk->duration_ticks > 0 && walk->walk_speed() > 0) {
                    sim.walk_speed = walk->walk_speed();
                    sim.walk = std::move(walk);
                }
                if (auto swim = animation(sim.rig.swim_animation()); swim && swim->duration_ticks > 0) sim.swim = std::move(swim);
            }
        }
        if (stats.missing_parts > 0 || stats.missing_textures > 0 || !stats.skeleton) {
            log::debug("Sim {}: {} parts, {} missing, {} textures missing{}", character_file.stem().string(), stats.parts,
                stats.missing_parts, stats.missing_textures, stats.skeleton ? "" : ", no skeleton");
        }
    } else {
        log::debug("Sim {} unavailable: {}", character_file.stem().string(), error);
    }
    m_model_ids[key] = id;
    return id;
}

bool NeighborhoodView::has_animation(const std::string& name) const
{
    return !name.empty() && m_resources.find(key_from_name(name, group_ids::Scenegraph, type_ids::Animation)).has_value();
}

std::shared_ptr<const Animation> NeighborhoodView::animation(const std::string& name)
{
    if (name.empty()) return nullptr;
    if (auto it = m_animations.find(name); it != m_animations.end()) return it->second;
    std::shared_ptr<const Animation> out;
    std::string error;
    if (auto data = m_resources.read(key_from_name(name, group_ids::Scenegraph, type_ids::Animation), error)) {
        if (auto a = Animation::parse(*data, error)) out = std::make_shared<const Animation>(std::move(*a));
    }
    if (!out) log::debug("Animation {} unavailable: {}", name, error.empty() ? "not found" : error);
    m_animations[name] = out;
    return out;
}

namespace {
// Buying at the register ("a2a-cashregister-purchaseitem-purchaser") was
// made for a book: the Sim holds it up for the cashier to see. Groceries
// come in a basket hanging from the same hand, which went up over the Sim's
// head. The basket goes on the counter instead, is rung up there and is
// taken off it again, while the other hand pays as before.
Animation with_basket_on_counter(const Animation& animation)
{
    using Key = AnimationChannel::Key;
    // Ticks; right, ahead and up from the Sim, the hand on the handle.
    static constexpr float kPath[][4] = {
        {0, 0.23f, 0.03f, 0.90f}, {320, 0.28f, 0.20f, 1.38f}, {640, 0.30f, 0.46f, 1.44f}, {900, 0.30f, 0.50f, 1.36f},
        {4250, 0.30f, 0.50f, 1.36f}, {4500, 0.30f, 0.46f, 1.44f}, {4900, 0.28f, 0.20f, 1.36f}, {5400, 0.21f, 0.0f, 0.89f},
        {6405, 0.21f, 0.03f, 0.88f}};
    // The hand as it hangs at the Sim's side, which keeps the basket level.
    static constexpr float kHanging[] = {0, 0, 27.5f};
    Animation out = animation;
    for (AnimationChannel& c : out.channels) {
        if (c.name != "r_handcontrol0") continue;
        if (c.attribute == AnimationChannel::Position && c.components.size() == 3) {
            for (size_t i = 0; i < 3; ++i) {
                c.components[i].clear();
                for (const auto& at : kPath) c.components[i].push_back({at[0], at[i + 1]});
            }
        } else if (c.attribute == AnimationChannel::Rotation && c.components.size() == 3) {
            for (size_t i = 0; i < 3; ++i) c.components[i] = {Key{0, kHanging[i]}};
        } else if (c.components.size() == 1) {
            // How much the arm follows it: until the basket is down again.
            c.components[0] = {Key{0, 1}, Key{5400, 1}, Key{5900, 0}};
        }
    }
    return out;
}

// An animation made for a seated Sim: a dining chair's "DN", a lounge
// chair's "LN", "sit".
bool made_seated(const std::string& name, const SimSkeleton& skeleton, const Animation& animation)
{
    if (name.find("-dn") != std::string::npos || name.find("-ln") != std::string::npos || name.find("sit") != std::string::npos ||
        name.ends_with("-table")) { // eating at one, seated: stood up, a Sim's face hung over the bowl
        return true;
    }
    // Most don't say so ("talkMe-seatedDining", "magazine-read"): a child
    // talking at the table tipped forward over its plate.
    static std::unordered_map<std::string, bool> known;
    const auto it = known.find(name);
    return it != known.end() ? it->second : known[name] = keyed_for_a_seat(skeleton, animation);
}

// An overlay at one moment, mirrored the other way than what it's laid over.
struct OverlayPose {
    Animation pose;
    bool replace = false; // it moves what the other animation moves too
    bool mirrored = false;
};

// The bones such an overlay moves, as they're named on the side it moves them.
std::unordered_set<std::string> overlaid_bones(const Animation& base, const Animation& overlay, bool mirrored, bool base_mirrored, bool replace)
{
    std::unordered_set<std::string> out;
    for (const AnimationChannel& c : overlay.channels) {
        if (!overlay.sim_target(c.target)) continue;
        const std::string bone = mirrored ? mirrored_bone(c.name) : c.name;
        const std::string in_base = base_mirrored ? mirrored_bone(bone) : bone;
        const bool moved = std::any_of(base.channels.begin(), base.channels.end(), [&](const AnimationChannel& b) {
            return b.attribute == c.attribute && b.name == in_base && base.sim_target(b.target);
        });
        if (replace || !moved) out.insert(bone);
    }
    return out;
}

// `overlay` without what a script's own animation moves (its bones by name,
// for the side it plays on).
Animation leaving(Animation overlay, const std::unordered_set<std::string>& moved, bool other_side)
{
    std::unordered_set<uint32_t> hashes;
    for (const std::string& bone : moved) hashes.insert(crc32_mpeg2(other_side ? mirrored_bone(bone) : bone));
    std::erase_if(overlay.channels, [&](const AnimationChannel& c) { return hashes.contains(crc32_mpeg2(c.name)); });
    std::erase_if(overlay.ik_chains, [&](const Animation::IkChain& c) { return hashes.contains(c.begin) || hashes.contains(c.end); });
    return overlay;
}
} // namespace

void NeighborhoodView::animate_sims(double dt)
{
    m_animation_time += dt;
    m_since_posed += dt;
    if (m_selected < 0 || m_animated_sims.empty() || m_since_posed < 1.0 / 30.0) return;
    m_since_posed = 0;
    std::set<int> posed;
    for (size_t i = m_lot_contents_start; i < m_instances.size(); ++i) {
        const int id = m_instances[i].model;
        auto it = m_animated_sims.find(id);
        if (it == m_animated_sims.end() || !m_instances[i].visible || !posed.insert(id).second) continue;
        AnimatedSim& sim = it->second;
        const Walker* walker = nullptr;
        const Activity* doing = nullptr;
        Walker* carrier = nullptr;
        const Walker* riding = nullptr;
        for (Walker& w : m_walkers) {
            if (w.instance == i && w.walking() && sim.walk) walker = &w;
            if (w.instance == i && w.activity && w.activity->animation) doing = &*w.activity;
            if (w.instance == i && !w.overlays.empty()) carrier = &w;
            if (w.instance == i && w.seat_pose) riding = &w;
        }
        if (riding && doing && doing->time < doing->animation->seconds()) riding = nullptr;
        if (riding) doing = nullptr, walker = nullptr, carrier = nullptr;
        const std::shared_ptr<const Animation>& base = riding ? riding->seat_pose : doing ? doing->animation : walker ? gait(sim, swimming(*walker)) : sim.animation;
        const Animation* shown = base.get();
        const bool base_mirrored = doing && doing->mirrored;
        std::optional<Animation> laid;     // `base` with the overlays on
        std::vector<OverlayPose> other_way; // those mirrored where it isn't (or the reverse): posed apart
        const Walker::Overlay* whole = nullptr; // the whole-body overlay shown, if any
        std::optional<gfx::Mat4> in_seat; // a whole-body overlay's place in a seat, from that of the pose under it
        if (carrier) {
            const bool holding = std::any_of(m_script_held.begin(), m_script_held.end(),
                [&](const auto& held) { return held.second == static_cast<int16_t>(carrier->object_id); });
            if (!holding) std::erase_if(carrier->overlays, [](const Walker::Overlay& o) { return o.carry; });
            // On a walk or a stance an overlay moves what it keys; a
            // script's own animation comes first where it moves it at all.
            // Once that's over and the Sim holds its last pose, an overlay
            // that moves (breathing at the table between bites, writing in a
            // diary) plays on, on its own clock. So it does under one that
            // moves only part of the Sim (chewing: the head and the face).
            const bool part = doing && !doing->layer_bones.empty();
            // (Not in the moment between one animation and the script's next:
            // the arms jumped to the breathing's for a frame at each bite.)
            constexpr double kBetween = 0.15;
            const bool finished = doing && doing->time >= base->seconds() + (doing->holding ? 0.0 : kBetween);
            for (const Walker::Overlay& o : carrier->overlays) {
                const bool over = (finished || (part && !o.whole_body)) && o.animation->duration_ticks > 1;
                // (The script's own animation is still playing. One that plays
                // none of its own, a dance, is all overlays: each shows as it
                // stands there.)
                const bool only_this = !doing && !walker && carrier->activity;
                if (o.whole_body && !over && !only_this) continue;
                if (o.whole_body && over) whole = &o;
                if (o.whole_body && over && carrier->seated_in) {
                    // Played from the seat by its own heading offset, not from
                    // where the animation that got the Sim there was: a child
                    // sat in a dining chair by its corner (45) swings its
                    // legs, looks around and just sits by 180, and turned
                    // right round through the chair's back. (One who sits
                    // down with a plate gets in from half a metre beside it.)
                    const float offset = o.mirrored ? -o.animation->heading_offset : o.animation->heading_offset;
                    in_seat = m_instances[i].world.inverse() * m_lot_world * gfx::Mat4::translation(carrier->x, carrier->y, carrier->z) *
                        gfx::Mat4::rotation_z(carrier->yaw - carrier->pending_turn + offset);
                }
                const double long_ = std::max(o.animation->seconds(), 1e-3f);
                const double at = o.loop || o.whole_body ? std::fmod(m_animation_time - o.since, long_) : std::min(m_animation_time - o.since, long_);
                const float at_tick = static_cast<float>(at / Animation::kSecondsPerTick);
                const bool replace = !doing || over;
                Animation held = o.animation->held_at(at_tick);
                if (over && !finished) held = leaving(std::move(held), doing->layer_bones, doing->layer_mirrored != o.mirrored);
                if (o.mirrored != base_mirrored) {
                    other_way.push_back({std::move(held), replace, o.mirrored});
                    continue;
                }
                Animation next = shown->with(held, replace);
                if (over && !o.whole_body && !made_seated(o.name, sim.rig.skeleton, *o.animation)) stand_root_up(sim.rig.skeleton, *o.animation, next);
                laid = std::move(next);
                shown = &*laid;
            }
        }
        const Animation& anim = *shown;
        const double length = std::max(anim.seconds(), 1e-3f);
        const double t = doing ? std::min(doing->time, length) : std::fmod(walker ? walker->walk_time : m_animation_time + sim.phase, length);
        const float tick = static_cast<float>(t / Animation::kSecondsPerTick);
        // Hand targets keyed from a node of the animation's IK object.
        IkObjectFrame ik_object;
        if (doing && (doing->ik_object || doing->ik_jig)) {
            const int16_t object = doing->ik_object, jig = doing->ik_jig;
            const int jig_slot = doing->ik_jig_slot;
            const gfx::Mat4 anchor = m_instances[i].world;
            const bool mirrored = doing->mirrored;
            std::optional<gfx::Mat4>* jig_world = &doing->ik_jig_world;
            ik_object = [this, object, anchor, mirrored, jig, jig_slot, jig_world](uint32_t hash, uint32_t mirror_hash) {
                // Played mirrored, a hand reaches for the node the game names
                // for that: the Sim's left hand (its right's chain, mirrored)
                // takes the seat by its left side, not by the right hand's
                // side (the arms crossed scooting in on a dining chair).
                if (mirrored && mirror_hash) hash = mirror_hash;
                return object_node(object, hash, anchor, mirrored, jig, jig_slot, jig_world);
            };
        }
        sim.ik_trace.clear();
        sim.ik_space = m_instances[i].world;
        sim.ik_mirrored = doing && doing->mirrored;
        auto pose = pose_skeleton(sim.rig.skeleton, anim, tick, Animation::Skeletons::Sim, &ik_object, &sim.ik_trace);
        if (doing && !doing->layer_bones.empty() && doing->layer_mirrored != doing->mirrored) {
            // An animation played over another's pose, one of them left for
            // right and the other not: the bones it moves (and those under
            // them) as it plays, hung from the rest as the other plays.
            std::vector<SimTransform> under = pose, over = pose;
            if (doing->mirrored) mirror_pose(sim.rig.skeleton, under);
            if (doing->layer_mirrored) mirror_pose(sim.rig.skeleton, over);
            const size_t n = std::min(pose.size(), sim.rig.skeleton.bones.size());
            std::vector<char> from_over(n, 0);
            for (size_t b = 0; b < n; ++b) {
                const auto& bone = sim.rig.skeleton.bones[b];
                const int parent = bone.parent >= 0 && static_cast<size_t>(bone.parent) < b ? bone.parent : -1;
                from_over[b] = doing->layer_bones.contains(bone.name) || (parent >= 0 && from_over[static_cast<size_t>(parent)]);
                const std::vector<SimTransform>& from = from_over[b] ? over : under;
                pose[b] = parent < 0 ? from[b] : pose[static_cast<size_t>(parent)] * (from[static_cast<size_t>(parent)].inverse() * from[b]);
            }
        } else if (doing && doing->mirrored) {
            mirror_pose(sim.rig.skeleton, pose);
        }
        for (const OverlayPose& o : other_way) {
            // The bones it moves, and those under them, as it has them on the
            // other side; the rest as they are.
            const Animation with = anim.with(o.pose, true);
            std::vector<SimTransform> over = pose_skeleton(sim.rig.skeleton, with, tick, Animation::Skeletons::Sim);
            if (o.mirrored) mirror_pose(sim.rig.skeleton, over);
            const auto bones = overlaid_bones(*base, o.pose, o.mirrored, base_mirrored, o.replace);
            const std::vector<SimTransform> under = pose;
            const size_t n = std::min(pose.size(), sim.rig.skeleton.bones.size());
            std::vector<char> from_over(n, 0);
            for (size_t b = 0; b < n; ++b) {
                const auto& bone = sim.rig.skeleton.bones[b];
                const int parent = bone.parent >= 0 && static_cast<size_t>(bone.parent) < b ? bone.parent : -1;
                from_over[b] = bones.contains(bone.name) || (parent >= 0 && from_over[static_cast<size_t>(parent)]);
                if (parent < 0) continue;
                const std::vector<SimTransform>& from = from_over[b] ? over : under;
                pose[b] = pose[static_cast<size_t>(parent)] * (from[static_cast<size_t>(parent)].inverse() * from[b]);
            }
        }
        if (in_seat) {
            SimTransform to;
            for (size_t r = 0; r < 3; ++r) {
                for (size_t c = 0; c < 4; ++c) to.m[r][c] = in_seat->m[c * 4 + r];
            }
            for (SimTransform& bone : pose) bone = to * bone;
        }
        if (m_sweep && doing && whole) sweep_check_laid_over(sim.rig.skeleton, *base, base_mirrored, pose, whole->name);
        const auto by_bone = joint_transforms(sim.rig.skeleton, pose);
        sim.last_pose = pose;
        for (const Walker& w : m_walkers) {
            if (w.instance == i) place_held_objects(w, sim.rig.skeleton, pose);
        }
        for (size_t m = 0; m < sim.model.meshes.size() && m < sim.rig.meshes.size(); ++m) {
            if (sim.rig.meshes[m].positions.empty()) continue;
            skin_sim_mesh(sim.rig.meshes[m], by_bone, sim.model.meshes[m], shape_weights(sim.rig.meshes[m], anim, tick));
            m_model_renderer.update_vertices(id, m, sim.model.meshes[m].vertices);
        }
        if (doing) {
            float top = 0;
            for (const ModelMesh& mesh : sim.model.meshes) {
                for (size_t v = 2; v < mesh.vertices.size(); v += 8) top = std::max(top, mesh.vertices[v]);
            }
            sim.posed_top = top > 0.3f ? top : sim.height;
        }
    }
}

void NeighborhoodView::load_decorations(const DbpfPackage& package)
{
    m_instances.clear();
    m_model_ids.clear();
    m_animated_sims.clear();
    m_animated_objects.clear();
    m_lot_contents.clear();
    m_lot_states.clear();
    m_relationships_of.clear();
    m_lot_residents.clear();
    m_resident_sims.clear();
    m_previews.clear();
    m_lot_walk_inputs.clear();
    m_lot_levels.clear();
    m_thumb_models.clear();
    m_model_renderer.clear();
    m_hood_decos.clear();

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
        const int id = it == m_objects.end() ? -1 : decoration_model(it->second);
        // Each one kept for the Decorations panel's hand and eyedropper.
        m_hood_decos.push_back({o.guid, o.position.x, o.position.y, o.position.z, o.rotation_deg, id < 0 ? SIZE_MAX : m_instances.size(), false});
        if (id < 0) {
            ++missing;
            return;
        }
        const float rad = o.rotation_deg * 3.14159265f / 180.0f;
        m_instances.push_back({id, to_view * gfx::Mat4::translation(o.position.x, o.position.y, o.position.z) * gfx::Mat4::rotation_z(rad)});
        ++placed;
    };
    for (const auto& o : deco->flora) place(o);
    index_hood_flora(deco->flora);
    for (const auto& o : deco->props) place(o);
    for (const auto& b : deco->bridges) {
        const int id = decoration_model(b.model_name());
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
    m_road_tiles = deco->roads; // built once the lots are placed: see add_roads()

    log::info("Decorations: {} flora, {} props, {} bridges, {} road tiles; {} placed from {} models, {} missing; {} textures ({} missing)",
        deco->flora.size(), deco->props.size(), deco->bridges.size(), deco->roads.size(), placed, m_model_ids.size(), missing,
        m_model_renderer.texture_count(), m_model_renderer.missing_texture_count());
}

void NeighborhoodView::load_lots(const DbpfPackage& package, const Neighborhood& hood)
{
    m_lot_contents_start = 0;
    m_lots.clear();
    for (const LotPreview& p : m_previews) m_model_renderer.remove(p.merged);
    m_previews.clear();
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
        float imposter_top = 0;
        for (const ModelMesh& mesh : model->meshes) {
            for (size_t v = 2; v < mesh.vertices.size(); v += 8) imposter_top = std::max(imposter_top, mesh.vertices[v]);
        }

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
        rec.community = lot->lot_type == 1;
        rec.x0 = lot->location_x * NeighborhoodTerrain::kGridSize;
        rec.y0 = lot->location_y * NeighborhoodTerrain::kGridSize;
        const bool quarter = (((turns % 4) + 4) % 4) % 2 == 1;
        rec.x1 = rec.x0 + (quarter ? d : w);
        rec.y1 = rec.y0 + (quarter ? w : d);
        rec.z = lot->height;
        rec.top = lot->height + imposter_top;
        rec.instance = m_instances.size() - 1;
        rec.world = world;
        rec.package = it->second.get();
        rec.household = family_members(package, static_cast<uint32_t>(lot->lot_id));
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

    // The game's road corners sit 0.4 over the neighborhood's ground. They are
    // laid on the ground instead, drawn over it (depth bias) rather than lifted
    // off it, so no gap shows under a road's edge; where a lot is, on the
    // lot's ground (the road is its street: the lot's own road and sidewalk
    // floors aren't drawn, see architecture_pieces).
    auto road_height = [this](float x, float y, float z) {
        constexpr float kEdge = 0.01f;
        for (const LotRecord& lot : m_lots) {
            if (x >= lot.x0 - kEdge && x <= lot.x1 + kEdge && y >= lot.y0 - kEdge && y <= lot.y1 + kEdge) return lot.z + 0.02f;
        }
        return z - 0.4f + 0.02f;
    };

    // One mesh per road texture, so each draws with a single call.
    std::unordered_map<std::string, ModelMesh> meshes;
    for (const auto& r : roads) {
        ModelMesh& mesh = meshes[r.texture_name(prefix, "_txtr")];
        mesh.material.texture = r.texture_name(prefix, "_txtr");
        mesh.material.depth_bias = 3; // over the lots' ground and floors and their imposters' street
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size() / 8);
        const int turns = quarter_turns(r.connections);
        for (int i = 0; i < 4; ++i) {
            const float* uv = kBase[(i + turns) % 4];
            mesh.vertices.insert(mesh.vertices.end(), {r.corners[i][0], r.corners[i][1], road_height(r.corners[i][0], r.corners[i][1], r.corners[i][2]), 0, 0, 1, uv[0], uv[1]});
        }
        // Split along the same diagonal as the ground's cell under it (from its
        // +x, -y corner to its -x, +y one), so on a slope the road follows the
        // ground instead of dipping under it.
        const auto& c = r.corners;
        const bool cross = (c[0][0] > c[2][0]) != (c[0][1] > c[2][1]); // corners 0 and 2 on that diagonal
        if (cross) mesh.indices.insert(mesh.indices.end(), {base + 0, base + 2, base + 3, base + 2, base + 0, base + 1});
        else mesh.indices.insert(mesh.indices.end(), {base + 0, base + 1, base + 3, base + 1, base + 2, base + 3});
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
        inst.highlight = m_selected < 0 && static_cast<int>(i) == m_hovered ? 0.6f : 0.0f;
    }
}

bool NeighborhoodView::open_lot(int32_t id)
{
    for (size_t i = 0; i < m_lots.size(); ++i) {
        if (m_lots[i].id != id) continue;
        if (static_cast<int>(i) != m_selected) select_lot(static_cast<int>(i));
        return true;
    }
    return false;
}

void NeighborhoodView::start_trip(int16_t sim)
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    if (m_trip && m_trip->at == lot.id) {
        // Leaving the community lot: back to the neighborhood, to go home from
        // there or on to another one.
        log::info("{} leaves {} by taxi", m_trip->names, lot.name.empty() ? std::format("lot {}", lot.id) : lot.name);
        leave_lot();
        end_trip_visit();
        m_trip->returning = true;
        return;
    }
    Walker* w = walker_by_id(static_cast<uint16_t>(sim));
    const auto o = m_vm_objects.find(sim);
    if (!w || o == m_vm_objects.end()) return;
    MovingSim going;
    if (const MovingSim* moved = resident_sim(*w)) going = *moved;
    else going.character = w->character;
    if (going.character.empty() && !going.body) {
        log::warn("Sim {} can't travel: no character file to bring it back from", sim);
        return;
    }
    going.guid = o->second.guid;
    if (going.first_name.empty()) going.first_name = notice_name(sim);
    Trip trip;
    trip.home = lot.id;
    trip.names = going.first_name.empty() ? std::string("The Sim") : going.first_name;
    trip.sims.push_back(std::move(going));
    trip.funds = m_lot_funds;
    trip.family = m_lot_family;
    send_off(sim);
    trip.sims.back().motives = o->second.motives;
    // (The neighborhood's copy, which it's made from on the community lot.)
    if (auto people = m_person_data.find(m_hood_folder); people != m_person_data.end()) people->second[o->second.guid] = o->second.person_data;
    m_trip = std::move(trip);
    log::info("{} leaves {} by taxi: pick a community lot to go to", m_trip->names, lot.name.empty() ? std::format("lot {}", lot.id) : lot.name);
    leave_lot();
}

std::optional<int16_t> NeighborhoodView::trip_driven_off()
{
    if (!m_trip || m_selected < 0 || m_trip->at != m_lots[static_cast<size_t>(m_selected)].id || !m_to_arrive.empty()) return std::nullopt;
    std::optional<int16_t> gone;
    for (const MovingSim& s : m_trip->sims) {
        const auto o = std::ranges::find_if(m_vm_objects, [&](const auto& e) { return e.second.person && e.second.guid == s.guid; });
        if (o == m_vm_objects.end()) continue;
        const Walker* w = walker_by_id(static_cast<uint16_t>(o->first));
        if (!w) continue;
        if (!w->away && !w->seated_in) m_trip->got_out = true;
        // (Seated in what isn't shown: the taxi, off the lot. One still
        // bringing them isn't shown yet either.)
        if (!w->away || !w->seated_in) return std::nullopt;
        gone = o->first;
    }
    return m_trip->got_out ? gone : std::nullopt;
}

void NeighborhoodView::end_trip_visit()
{
    if (!m_trip || m_trip->at == 0 || (m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].id == m_trip->at)) return;
    const int32_t at = m_trip->at;
    // The visitors were added at the end of the lot's contents: those go.
    if (auto r = m_lot_residents.find(at); r != m_lot_residents.end()) {
        size_t first = SIZE_MAX;
        for (const size_t k : r->second) first = std::min(first, k);
        // (With them go the Sims scripts brought on after: the clerk.)
        std::erase_if(m_lot_sim_ids[at], [&](const auto& e) { return e.first >= first; });
        std::erase_if(m_lot_sim_files[at], [&](const auto& e) { return e.first >= first; });
        if (auto c = m_lot_contents.find(at); c != m_lot_contents.end() && first < c->second.size()) c->second.resize(first);
        m_lot_residents.erase(r);
    }
    m_resident_sims.erase(at);
    m_trip->at = 0;
}

void NeighborhoodView::select_lot(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= m_lots.size()) return;
    if (m_trip && m_selected < 0) {
        // On a trip: a community lot has the Sims arrive at its curb; their
        // home lot has them home again.
        const LotRecord& to = m_lots[static_cast<size_t>(index)];
        if (to.id == m_trip->home) {
            // (Left with Escape rather than by taxi: what they bought comes
            // home all the same.)
            if ((m_trip->at != 0 || m_trip->returning) && m_shopping_home.empty()) {
                for (const MovingSim& s : m_trip->sims) m_shopping_home.push_back(s.guid);
            }
            // The taxi they left in brings them.
            if (m_trip->returning) {
                for (const MovingSim& s : m_trip->sims) m_to_arrive.push_back(s.guid);
            }
            end_trip_visit();
            m_trip_over = std::exchange(m_trip, std::nullopt);
        } else if (to.community && to.id != m_trip->at) {
            end_trip_visit();
            if (move_in_family(to.id, m_trip->sims) > 0) {
                m_trip->at = to.id;
                m_trip->returning = false;
                m_trip->got_out = false;
                for (const MovingSim& s : m_trip->sims) m_to_arrive.push_back(s.guid);
            }
        }
    }
    if (m_selected < 0) m_saved_camera = m_rig.goal();
    keep_lot_state();
    m_selected = index;
    const LotRecord& lot = m_lots[static_cast<size_t>(index)];
    gfx::OrbitCamera goal = m_rig.goal();
    goal.target = mirror({(lot.x0 + lot.x1) / 2, lot.z, (lot.y0 + lot.y1) / 2});
    goal.distance = std::max(lot.x1 - lot.x0, lot.y1 - lot.y0) * 1.3f + 25.0f;
    set_camera_limits();
    m_rig.fly_to(goal);
    unload_lot_contents();
    load_lot_contents(lot);
    set_highlights();
    start_lot_intro();
    log::info("Opened lot {} ({}x{})", lot.id, (lot.x1 - lot.x0) / NeighborhoodTerrain::kGridSize, (lot.y1 - lot.y0) / NeighborhoodTerrain::kGridSize);
}

void NeighborhoodView::load_lot_contents(const LotRecord& lot)
{
    m_lot_contents_start = m_instances.size();
    if (!lot.package) return;
    auto cached = m_lot_contents.find(lot.id);
    if (cached == m_lot_contents.end()) cached = m_lot_contents.emplace(lot.id, build_lot_contents(lot)).first;
    m_instances.insert(m_instances.end(), cached->second.begin(), cached->second.end());
    m_lot_world = gfx::Mat4::game_to_view() * lot.world;
    // Objects animated on an earlier visit keep their own model copies (and,
    // on a lot kept as it was left, how they're posed).
    const bool kept = m_lot_states.contains(lot.id);
    for (auto& [key, a] : m_animated_objects) {
        if (static_cast<int32_t>(key >> 32) != lot.id) continue;
        const size_t i = m_lot_contents_start + static_cast<size_t>(key & 0xFFFFFFFFu);
        if (i < m_instances.size()) m_instances[i].model = a.model;
        if (!kept) reset_object_pose(static_cast<size_t>(key & 0xFFFFFFFFu));
    }
    if (auto doors = m_lot_doors.find(lot.id); doors != m_lot_doors.end() && !kept)
        for (Door& d : doors->second) d.open = 0;
    load_lot_ground(lot);
    set_up_walkers(lot);
    // The lot opens on the ground floor (or the picked Sim's), in the wall mode last used.
    m_view_level = -1000;
    int level = 0;
    if (auto it = m_lot_levels.find(lot.id); it != m_lot_levels.end()) level = it->second.ground;
    if (m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size()) level = m_walkers[static_cast<size_t>(m_selected_sim)].level;
    set_view_level(level);
    if (m_view_level < 0) m_view_level = 0;
    if (!kept) restore_buy_changes(lot);
    show_lot_view();
}

void NeighborhoodView::start_lot_intro()
{
    if (m_selected < 0) return;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto mail = m_lot_mailbox.find(lot.id);
    if (mail == m_lot_mailbox.end() || m_lot_contents_start + mail->second >= m_instances.size()) return;
    const gfx::Mat4& m = m_instances[m_lot_contents_start + mail->second].world;
    const gfx::Vec3 box = mirror({m.m[12], m.m[13], m.m[14]});
    const gfx::Vec3 center = mirror({(lot.x0 + lot.x1) / 2, lot.z, (lot.y0 + lot.y1) / 2});
    // The front: the side of the lot its mailbox stands on, by the street.
    gfx::Vec3 out{box.x - center.x, 0, box.z - center.z};
    const float reach = std::sqrt(gfx::dot(out, out));
    if (reach < 1e-3f) return;
    out = out * (1.0f / reach);
    const float front = std::atan2(out.x, out.z); // a camera at this yaw looks at the lot from the street
    const float size = std::max(lot.x1 - lot.x0, lot.y1 - lot.y0);

    gfx::OrbitCamera from = m_rig.goal();
    from.target = center + gfx::Vec3{0, 2, 0};
    from.yaw = front + 0.9f;
    from.pitch = 0.6f;
    from.distance = size * 1.1f + 20;
    gfx::OrbitCamera street = from;
    street.target = box + gfx::Vec3{0, 1.5f, 0} - out * 2.0f;
    street.yaw = front;
    street.pitch = 0.1f;
    street.distance = 9;
    // Then play, close in by the front walk, turned to the nearest diagonal as the game's camera always is.
    m_intro_play_camera = street;
    m_intro_play_camera.target = gfx::Vec3{box.x, center.y, box.z} - out * 3.0f;
    m_intro_play_camera.yaw = 0.785398f + std::round((front - 0.785398f) / 1.5707963f) * 1.5707963f;
    m_intro_play_camera.distance = 16;
    m_rig.play_shot(from, street, 7.0f);
    m_camera = m_rig.camera();

    // The whole building shows, up to its roof.
    m_intro_wall_mode = m_wall_mode;
    m_intro_view_level = m_view_level;
    m_lot_intro = true;
    if (auto levels = m_lot_levels.find(lot.id); levels != m_lot_levels.end()) set_view_level(levels->second.top);
    set_wall_mode(WallMode::Roof);
}

void NeighborhoodView::end_lot_intro()
{
    if (!m_lot_intro) return;
    m_lot_intro = false;
    m_rig.end_shot();
    m_rig.fly_to(m_intro_play_camera);
    set_view_level(m_intro_view_level);
    set_wall_mode(m_intro_wall_mode);
}

void NeighborhoodView::load_lot_ground(const LotRecord& lot, const GroundPaint* paint)
{
    m_lot_terrain.clear();
    std::string error;
    auto arch = lot_architecture(lot, error);
    auto ground = arch ? LotGround::load(*lot.package, error) : std::nullopt;
    if (ground) fit_new_lot_ground(lot.id, *ground);
    if (!ground) {
        log::debug("Lot {} keeps its imposter ground: {}", lot.id, error);
        return;
    }
    // Painted in Build mode: those paints instead of the lot's own.
    if (!paint && arch->painted) paint = &*arch->painted;
    if (paint) {
        ground->textures.paints = paint->textures;
        ground->mask_width = paint->mask_width;
        ground->mask_height = paint->mask_height;
        ground->masks = paint->masks;
    }
    auto image = [this](const std::string& name) {
        if (auto it = m_ground_images.find(name); it != m_ground_images.end()) return it->second;
        gfx::LotTerrainRenderer::Image img;
        std::string e;
        if (!m_models.load_texture(name + "_txtr", img.rgba, img.width, img.height, e, nullptr)) {
            log::debug("Ground texture {} unavailable: {}", name, e);
            img = {};
        }
        return m_ground_images[name] = img;
    };
    std::vector<gfx::LotTerrainRenderer::Image> paints;
    for (const std::string& p : ground->textures.paints) paints.push_back(image(p));
    const LotSurface surface = build_ground(*arch);
    m_lot_terrain.set_ground(surface.vertices, surface.indices, image(ground->textures.base), paints, ground->mask_width,
        ground->mask_height, ground->masks);
    const LotSurface water = build_water(*arch, *ground);
    m_lot_terrain.set_water(water.vertices, water.indices);
    index_lot_ambience(lot.id, *arch, water.vertices);
    m_lot_world = gfx::Mat4::game_to_view() * lot.world;
    // The neighborhood's terrain gives way inside the lot (pools are dug into it).
    m_lot_cutout = ground_cutout(lot, *arch);
    if (lot.instance < m_instances.size()) {
        m_instances[lot.instance].visible = false;
        m_hidden_imposter = lot.instance;
    }
    log::info("Lot {}: ground of {} triangles with {} paints, {} water triangles, {} pools", lot.id, surface.indices.size() / 3,
        paints.size(), water.indices.size() / 3, ground->pools.size());
}

namespace {

// "a, b" as its names.
std::vector<std::string> comma_list(const std::string& s)
{
    std::vector<std::string> out;
    for (size_t at = 0; at < s.size();) {
        const size_t end = std::min(s.find(',', at), s.size());
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

std::string lowercase(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool starts_with_ci(const std::string& s, std::string_view prefix) { return lowercase(s).starts_with(prefix); }

// The modular stair style in a piece's name ("staircasemodular<style>...").
std::optional<std::string> stair_style(const std::string& name)
{
    std::string n = lowercase(name);
    if (!n.starts_with("staircasemodular")) return std::nullopt;
    n = n.substr(16);
    size_t cut = n.size();
    for (const char* w : {"with", "left", "right", "norailing", "railing", "top", "end"}) {
        const size_t at = n.find(w);
        if (at != std::string::npos && at > 0) cut = std::min(cut, at);
    }
    return n.substr(0, cut);
}

struct TileKey {
    int x, y, z;
    bool operator==(const TileKey&) const = default;
};
struct TileKeyHash {
    size_t operator()(const TileKey& t) const noexcept { return std::hash<int64_t>{}((int64_t(t.x) * 73856093) ^ (int64_t(t.y) * 19349663) ^ (int64_t(t.z) * 83492791)); }
};
// Unit wall pieces on the lot, by level and doubled midpoint.
struct WallEdges {
    std::set<std::tuple<int, long, long>> edges;
    const Array3D* elevation = nullptr;

    explicit WallEdges(const LotArchitecture& arch) : elevation(&arch.elevation)
    {
        std::unordered_map<int32_t, const WallGraph::Position*> at;
        for (const auto& p : arch.wall_graph.positions) at[p.id] = &p;
        for (const auto& line : arch.wall_graph.lines) {
            auto layer = arch.wall_layer.walls.find(line.layer);
            if (layer != arch.wall_layer.walls.end() && static_cast<uint32_t>(layer->second.type) > 255) continue; // fence
            auto a = at.find(line.from), b = at.find(line.to);
            if (a == at.end() || b == at.end()) continue;
            const float dx = b->second->x - a->second->x, dy = b->second->y - a->second->y;
            if (dx != 0 && dy != 0) continue; // diagonal walls cast no wall shadows
            const int steps = static_cast<int>(std::lround(std::abs(dx) + std::abs(dy)));
            const int level = a->second->level - arch.base_floor;
            for (int s = 0; s < steps; ++s) {
                const float t = (s + 0.5f) / steps;
                edges.insert({level, std::lround((a->second->x + dx * t) * 2), std::lround((a->second->y + dy * t) * 2)});
            }
        }
    }
    // The level whose floor is at height z on the tile holding (x, y).
    int level_at(float x, float y, float z) const
    {
        int level = 0;
        const int cx = static_cast<int>(std::floor(x)), cy = static_cast<int>(std::floor(y));
        for (int l = 0; l < elevation->depth; ++l) {
            if (elevation->f32(l, cx, cy) <= z + 0.1f) level = l;
        }
        return level;
    }
    bool wall_at(int level, float x, float y) const { return edges.contains({level, std::lround(x * 2), std::lround(y * 2)}); }
};

// For each wall-shadow part of `model` (in mesh order), whether a wall stands
// where it falls, for the object placed by `local` (object to lot space).
std::vector<bool> wall_shadows_to_keep(const Model& model, const gfx::Mat4& local, const WallEdges& walls)
{
    std::vector<bool> keep;
    const float* m = local.m;
    auto to_lot = [&](float x, float y, float& lx, float& ly) {
        lx = m[0] * x + m[4] * y + m[12];
        ly = m[1] * x + m[5] * y + m[13];
    };
    const int level = walls.level_at(m[12], m[13], m[14]);
    for (const ModelMesh& mesh : model.meshes) {
        if (!is_wall_shadow(mesh.part)) continue;
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        for (uint32_t i : mesh.indices) {
            for (int a = 0; a < 2; ++a) {
                lo[a] = std::min(lo[a], mesh.vertices[i * 8 + a]);
                hi[a] = std::max(hi[a], mesh.vertices[i * 8 + a]);
            }
        }
        bool any = false;
        // A plane across x (west/east) or y (south/north), just inside the
        // tile edge where a wall's face would be.
        const int across = (hi[0] - lo[0]) < (hi[1] - lo[1]) ? 0 : 1;
        const int along = 1 - across;
        if (hi[across] >= lo[across]) {
            const float c = (lo[across] + hi[across]) / 2;
            const float edge = std::round(c - 0.5f) + 0.5f;
            for (float t = std::round(lo[along]); t <= hi[along] - 0.25f && !any; t += 1.0f) {
                float p[2];
                p[across] = edge;
                p[along] = t;
                float lx, ly;
                to_lot(p[0], p[1], lx, ly);
                any = walls.wall_at(level, lx, ly);
            }
        }
        keep.push_back(any);
    }
    return keep;
}

TileKey tile_of(const float p[3])
{
    return {static_cast<int>(std::floor(p[0])), static_cast<int>(std::floor(p[1])), static_cast<int>(std::lround(p[2] * 4))};
}

// Puts `object` at `at` (a node of its container's model, in the model's
// space) on `container`.
// What an object's saved root bones do to its model, which is made as it
// rests: nothing for most.
gfx::Mat4 saved_root_pose(const LotObject& object, const Model& model)
{
    const auto rest = model.nodes.find("root_rot");
    if (object.roots.size() != 2 || rest == model.nodes.end()) return {};
    auto matrix = [](const float* t, const float* q) { return gfx::Mat4::translation(t[0], t[1], t[2]) * gfx::Mat4::rotation(q[0], q[1], q[2], q[3]); };
    const float back[4] = {-rest->second.q[0], -rest->second.q[1], -rest->second.q[2], rest->second.q[3]};
    const float none[3] = {}, still[4] = {0, 0, 0, 1};
    const float away[3] = {-rest->second.t[0], -rest->second.t[1], -rest->second.t[2]};
    return matrix(object.roots[0].position, object.roots[0].rotation) * matrix(object.roots[1].position, object.roots[1].rotation) *
        matrix(none, back) * matrix(away, still);
}

void place_on(LotObject& object, const LotObject& container, const sg::Transform& at)
{
    const float* a = container.rotation;
    const float* b = at.q;
    // Rotate the node's offset by the container's rotation: q * v * q^-1.
    const float* v = at.t;
    const float tx = 2 * (a[1] * v[2] - a[2] * v[1]), ty = 2 * (a[2] * v[0] - a[0] * v[2]), tz = 2 * (a[0] * v[1] - a[1] * v[0]);
    object.position[0] = container.position[0] + v[0] + a[3] * tx + (a[1] * tz - a[2] * ty);
    object.position[1] = container.position[1] + v[1] + a[3] * ty + (a[2] * tx - a[0] * tz);
    object.position[2] = container.position[2] + v[2] + a[3] * tz + (a[0] * ty - a[1] * tx);
    object.rotation[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    object.rotation[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    object.rotation[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    object.rotation[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

} // namespace

namespace {
// Puts `material` on the meshes of `model` in group `part` (all for an
// empty one); true if any changed.
bool use_material(Model& model, const std::string& part, const ModelMaterial& material)
{
    bool changed = false;
    for (ModelMesh& mesh : model.meshes) {
        if (!part.empty() && lowercase(mesh.part) != part) continue;
        const bool same = mesh.material.texture == material.texture && mesh.material.diffuse[0] == material.diffuse[0] &&
            mesh.material.diffuse[1] == material.diffuse[1] && mesh.material.diffuse[2] == material.diffuse[2];
        if (same) continue;
        // (Which side shows is the mesh's own.)
        const bool cull = mesh.material.cull_back_faces;
        mesh.material = material;
        mesh.material.cull_back_faces = cull;
        changed = true;
    }
    return changed;
}
} // namespace

int NeighborhoodView::model_variant(const std::string& cres_name, const std::vector<bool>& keep, const std::string& cutout, const Materials& materials)
{
    std::string key = cres_name + "#";
    for (bool k : keep) key += k ? '1' : '0';
    if (!cutout.empty()) key += "#cut:" + cutout;
    for (const auto& [part, material] : materials) key += "#" + part + "=" + lowercase(material);
    if (auto it = m_model_ids.find(key); it != m_model_ids.end()) return it->second;
    std::string error;
    int id = -1;
    if (auto model = m_models.load(cres_name, error)) {
        const VariantRecipe recipe{keep, cutout, materials};
        const Model trimmed = made_model(*model, recipe);
        id = m_model_renderer.add(trimmed);
        note_glows(id, trimmed);
        note_bounds(id, trimmed);
        note_mirror(id, trimmed);
        m_variant_recipes[id] = recipe;
    }
    m_model_ids[key] = id;
    return id;
}

Model NeighborhoodView::made_model(const Model& model, const VariantRecipe& recipe)
{
    Model whole = model;
    for (const auto& [part, material] : recipe.materials) {
        if (const auto m = m_models.shared_material(material)) use_material(whole, part, *m);
    }
    Model trimmed = whole;
    trimmed.meshes.clear();
    size_t k = 0;
    for (ModelMesh& mesh : whole.meshes) {
        if (is_wall_shadow(mesh.part) && !(k < recipe.keep.size() && recipe.keep[k++])) continue;
        trimmed.meshes.push_back(std::move(mesh));
        if (!recipe.cutout.empty() && is_counter_top(trimmed.meshes.back().part)) cut_counter_top(trimmed.meshes.back(), recipe.cutout);
    }
    return trimmed;
}

NeighborhoodView::Materials NeighborhoodView::saved_materials(const std::string& resource,
    const std::vector<std::pair<std::string, std::string>>& saved, const Model& model)
{
    Materials out;
    if (starts_with_ci(resource, "lighting")) return out;
    for (const auto& [part, material] : saved) {
        const std::string group = lowercase(part);
        const auto mesh = std::find_if(model.meshes.begin(), model.meshes.end(), [&](const ModelMesh& m) { return lowercase(m.part) == group; });
        if (mesh == model.meshes.end()) continue;
        const auto m = m_models.shared_material(material);
        if (m && (m->texture != mesh->material.texture || m->visible != mesh->material.visible)) out[group] = material;
    }
    return out;
}

std::vector<gfx::ModelInstance> NeighborhoodView::build_lot_contents(const LotRecord& lot)
{
    std::vector<gfx::ModelInstance> out;
    const gfx::Mat4 to_view = gfx::Mat4::game_to_view();
    LotWalkInputs walk_inputs;

    struct Item {
        LotObject object;
        uint32_t instance = 0;
        std::filesystem::path character; // a person's character file
    };
    // Sims' character files sit beside the lots, in <hood>/Characters.
    const std::filesystem::path characters = lot.package->path().parent_path().parent_path() / "Characters";
    std::vector<Item> all;
    size_t unreadable = 0;
    for (const auto& e : lot.package->entries()) {
        if (e.key.type != type_ids::LotObject) continue;
        std::string error;
        auto data = lot.package->read(e, error);
        auto obj = data ? LotObject::parse(*data, error) : std::nullopt;
        if (!obj) {
            ++unreadable;
            continue;
        }
        std::filesystem::path character;
        if (obj->kind == "cPerson") {
            character = person_character_file(*data, characters_by_guid(characters));
        }
        all.push_back({std::move(*obj), e.key.instance, std::move(character)});
    }
    // The game sends visitors home when a family's lot opens: a Sim saved on
    // the lot who isn't one of the household (Don Lothario on the Goths' lot,
    // the Capps and Monties at the Summerdreams') isn't there. Only the
    // household's own Sims stay.
    size_t visitors_home = 0;
    if (!lot.household.empty()) {
        std::map<std::filesystem::path, uint32_t> guid_of;
        for (const auto& [guid, file] : characters_by_guid(characters)) guid_of.emplace(file, guid);
        std::erase_if(all, [&](const Item& item) {
            if (item.character.empty()) return false;
            const auto g = guid_of.find(item.character);
            const bool visitor = g != guid_of.end() &&
                std::find(lot.household.begin(), lot.household.end(), g->second) == lot.household.end();
            visitors_home += visitor ? 1 : 0;
            return visitor;
        });
    }
    if (visitors_home) log::info("Lot {}: {} visiting Sims sent home", lot.id, visitors_home);

    // Only objects the lot's object manager lists exist; the rest are records
    // of deleted or moved objects. Modular stairs are listed by only some of
    // their pieces: a piece stays when it joins (same style, step by step) one
    // that stays.
    const auto live = live_object_ids(*lot.package);
    std::vector<bool> keep(all.size());
    for (size_t i = 0; i < all.size(); ++i) keep[i] = !live || live->contains(all[i].instance);
    std::vector<std::optional<std::string>> styles(all.size());
    for (size_t i = 0; i < all.size(); ++i) styles[i] = stair_style(all[i].object.resource);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < all.size(); ++i) {
            if (keep[i] || !styles[i]) continue;
            const float* p = all[i].object.position;
            for (size_t j = 0; j < all.size() && !keep[i]; ++j) {
                if (!keep[j] || styles[j] != styles[i]) continue;
                const float* q = all[j].object.position;
                if (std::hypot(p[0] - q[0], p[1] - q[1]) <= 0.6f && std::abs(p[2] - q[2]) <= 0.5f) keep[i] = changed = true;
            }
        }
    }
    // A record whose id now belongs to another kind of object is a ghost: the
    // game gives a deleted object's id to a new object, and the old record can
    // stay behind under it (a piano or counter where stairs now are, a second
    // chimney cap over the chimney). An object draws only its own models
    // (its "Model - Names" list). Modular stair pieces aren't objects of their
    // own (their ids mean nothing): they're left to the stairs check above.
    size_t ghost_records = 0;
    {
        const auto guids = object_guids(*lot.package);
        std::unordered_map<uint32_t, std::vector<std::string>> names_of; // models by GUID
        for (size_t i = 0; i < all.size(); ++i) {
            const LotObject& o = all[i].object;
            if (!keep[i] || styles[i] || o.kind == "cPerson" || o.resource.empty()) continue;
            const auto guid = guids.find(static_cast<uint16_t>(all[i].instance));
            if (guid == guids.end()) continue;
            auto names = names_of.find(guid->second);
            if (names == names_of.end()) {
                const ObjectDefinition* def = m_definitions.find(guid->second);
                names = names_of.emplace(guid->second, def ? object_model_names(m_resources, *def) : std::vector<std::string>{}).first;
            }
            if (names->second.empty()) continue; // not installed, or no list: can't tell
            if (std::find(names->second.begin(), names->second.end(), lowercase(o.resource)) == names->second.end()) {
                keep[i] = false;
                ++ghost_records;
            }
        }
    }
    const size_t dead = static_cast<size_t>(std::count(keep.begin(), keep.end(), false));

    // What sits in another object's slot (a sink in its counter, a lamp on
    // its table, a phone on a desk) is saved at the lot's corner: the game
    // keeps it where the container's slot is. The saved state names the
    // container and slot; the container's SLOT names the bone in its model.
    size_t in_slots = 0;
    std::unordered_set<size_t> slotted; // (indices into `all`)
    std::unordered_map<size_t, std::string> cutouts; // counter (index into `all`) -> the mask of the sink in it
    {
        std::string state_error;
        const auto states = load_object_states(*lot.package, state_error);
        std::unordered_map<uint32_t, size_t> by_instance;
        for (size_t i = 0; i < all.size(); ++i) {
            if (keep[i]) by_instance.emplace(all[i].instance, i);
        }
        auto at_corner = [](const LotObject& o) { return std::abs(o.position[0]) < 0.01f && std::abs(o.position[1]) < 0.01f; };
        enum : uint8_t { Unseen, Failed, Placed };
        std::vector<uint8_t> result(all.size(), Unseen);
        std::function<bool(size_t, int)> place = [&](size_t i, int depth) -> bool {
            if (!at_corner(all[i].object)) return true;
            if (result[i] != Unseen) return result[i] == Placed;
            result[i] = Failed;
            if (depth > 4) return false;
            const auto state = states.find(static_cast<uint16_t>(all[i].instance));
            if (state == states.end() || state->second.data.size() < 4) return false;
            const int container = state->second.data[2], slot = state->second.data[3];
            const auto held_by = by_instance.find(static_cast<uint32_t>(container));
            if (container <= 0 || slot < 0 || held_by == by_instance.end()) return false;
            const LotObject& c = all[held_by->second].object;
            // Sims hold things too (rings, a plumbob's holder): not drawn here.
            if (c.kind == "cPerson" || c.resource.empty() || !place(held_by->second, depth + 1)) return false;
            const auto c_state = states.find(static_cast<uint16_t>(container));
            const ObjectDefinition* def = c_state != states.end() ? m_definitions.find(c_state->second.guid) : nullptr;
            const auto bone = def ? slot_bone(*def, slot) : std::nullopt;
            if (!bone) return false;
            std::string error;
            const auto model = m_models.load(c.resource + "_cres", error);
            if (!model) return false;
            sg::Transform at;
            if (!bone->empty()) {
                const auto node = model->nodes.find(*bone);
                if (node == model->nodes.end()) return false;
                at = node->second;
            }
            // What it is saved with there is how it is turned in the slot: a
            // rack of games on a counter faces the shop, not the wall behind.
            sg::Transform own;
            std::ranges::copy(all[i].object.rotation, own.q);
            place_on(all[i].object, c, at);
            const LotObject in_slot = all[i].object;
            place_on(all[i].object, in_slot, own);
            slotted.insert(i);
            result[i] = Placed;
            if (const auto held = m_models.load(all[i].object.resource + "_cres", error); held && !held->cutout.empty()) {
                cutouts[held_by->second] = held->cutout;
            }
            return true;
        };
        for (size_t i = 0; i < all.size(); ++i) {
            const LotObject& o = all[i].object;
            if (keep[i] && !o.resource.empty() && o.kind != "cPerson" && at_corner(o)) place(i, 0);
        }
        in_slots = static_cast<size_t>(std::count(result.begin(), result.end(), Placed));
    }
    // A counter can be saved twice at one spot, both copies live: the copy
    // without the sink would cover the hole cut in the one holding it.
    for (const auto& [c, mask] : cutouts) {
        const LotObject& counter = all[c].object;
        for (size_t j = 0; j < all.size(); ++j) {
            const LotObject& o = all[j].object;
            if (j == c || !keep[j] || lowercase(o.resource) != lowercase(counter.resource)) continue;
            bool same = true;
            for (int k = 0; k < 3; ++k) same = same && std::abs(o.position[k] - counter.position[k]) < 0.01f;
            for (int k = 0; k < 4; ++k) same = same && std::abs(o.rotation[k] - counter.rotation[k]) < 0.01f;
            if (same) keep[j] = false;
        }
    }

    // Two different doors or windows at one spot: the newer replaced the older.
    std::map<std::tuple<long, long, long>, std::vector<size_t>> spots;
    for (size_t i = 0; i < all.size(); ++i) {
        if (!keep[i] || !is_opening_name(all[i].object.resource)) continue;
        const float* p = all[i].object.position;
        spots[{std::lround(p[0] * 100), std::lround(p[1] * 100), std::lround(p[2] * 100)}].push_back(i);
    }
    size_t replaced = 0;
    for (const auto& [spot, list] : spots) {
        size_t newest = list.front();
        bool differ = false;
        for (size_t i : list) {
            if (all[i].instance > all[newest].instance) newest = i;
            differ = differ || lowercase(all[i].object.resource) != lowercase(all[list.front()].object.resource);
        }
        if (!differ) continue;
        for (size_t i : list) {
            if (lowercase(all[i].object.resource) != lowercase(all[newest].object.resource)) keep[i] = false, ++replaced;
        }
    }

    // Wall holes for every door and window.
    auto shape_of = [&](const std::string& resource) -> const OpeningShape* {
        const std::string key = lowercase(resource);
        auto it = m_opening_shapes.find(key);
        if (it == m_opening_shapes.end()) {
            std::string error;
            std::optional<OpeningShape> shape;
            if (auto model = m_models.load(resource + "_cres", error)) shape = measure_opening(*model, key.starts_with("door"));
            it = m_opening_shapes.emplace(key, std::move(shape)).first;
        }
        return it->second ? &*it->second : nullptr;
    };
    auto find_openings = [&] {
        std::vector<WallOpening> openings;
        for (size_t i = 0; i < all.size(); ++i) {
            if (!keep[i] || !is_opening_name(all[i].object.resource)) continue;
            if (const OpeningShape* shape = shape_of(all[i].object.resource)) add_openings(all[i].object, i, *shape, openings);
        }
        return openings;
    };
    std::vector<WallOpening> openings = find_openings();
    // Different doors or windows whose holes overlap on one wall line: one
    // replaced the other, even when their spots differ a little. Keep the newest.
    {
        std::map<size_t, std::vector<const WallOpening*>> by_owner;
        for (const WallOpening& o : openings) by_owner[o.owner].push_back(&o);
        std::vector<std::pair<size_t, WallOpening>> extents;
        for (const auto& [owner, pieces] : by_owner) extents.emplace_back(owner, opening_extent(pieces));
        bool any = false;
        for (size_t i = 0; i < extents.size(); ++i) {
            for (size_t j = i + 1; j < extents.size(); ++j) {
                const Item& a = all[extents[i].first];
                const Item& b = all[extents[j].first];
                if (lowercase(a.object.resource) == lowercase(b.object.resource) &&
                    std::equal(a.object.position, a.object.position + 3, b.object.position)) {
                    continue;
                }
                if (is_gate_name(a.object.resource) != is_gate_name(b.object.resource)) continue;
                if (openings_overlap(extents[i].second, extents[j].second)) {
                    keep[a.instance < b.instance ? extents[i].first : extents[j].first] = false;
                    any = true;
                    ++replaced;
                }
            }
        }
        if (any) openings = find_openings();
    }

    std::vector<bool> cut;
    LotLevels levels;
    m_lot_openings[lot.id] = openings;
    architecture_pieces(lot, openings, cut, levels);
    for (LotLevels::Piece& piece : levels.pieces) {
        piece.content = out.size();
        out.push_back({piece.model, to_view * lot.world});
    }

    std::string arch_error;
    const std::optional<LotArchitecture> lot_arch = lot_architecture(lot, arch_error);
    std::optional<WallEdges> wall_edges;
    if (lot_arch) wall_edges.emplace(*lot_arch);

    // Fence rails and posts.
    size_t fence_pieces = 0, fence_missing = 0, lone_gates = 0;
    {
        if (!m_fence_styles_loaded) {
            m_fence_styles = load_fence_styles(m_resources);
            m_fence_styles_loaded = true;
            log::info("Catalog: {} fence styles", m_fence_styles.size());
        }
        if (lot_arch) {
            // Gates fill a tile edge of their fence (two-tile gates reach one
            // tile along their +x), in place of its rail.
            // A gate on no fence was left behind when its fence went.
            std::vector<std::array<float, 2>> fence_edges; // middles of the fence lines
            {
                std::unordered_map<int32_t, const WallGraph::Position*> corners;
                for (const auto& p : lot_arch->wall_graph.positions) corners[p.id] = &p;
                for (size_t l = 0; l < lot_arch->wall_graph.lines.size(); ++l) {
                    const WallGraph::Line& line = lot_arch->wall_graph.lines[l];
                    const auto a = corners.find(line.from), b = corners.find(line.to);
                    if (a == corners.end() || b == corners.end() || static_cast<uint32_t>(wall_line_type(*lot_arch, l)) <= 255) continue;
                    fence_edges.push_back({(a->second->x + b->second->x) / 2, (a->second->y + b->second->y) / 2});
                }
            }
            std::vector<FenceGap> gaps;
            for (size_t i = 0; i < all.size(); ++i) {
                const LotObject& o = all[i].object;
                if (!keep[i] || !is_gate_name(o.resource)) continue;
                const float yaw = object_yaw(o), s = std::sin(yaw), c = std::cos(yaw);
                const int reach = lowercase(o.resource).find("twotile") != std::string::npos ? 1 : 0;
                std::vector<FenceGap> own;
                for (int k = 0; k <= reach; ++k) own.push_back({o.position[0] + k * c + s / 2, o.position[1] + k * s - c / 2, o.position[2]});
                const bool on_fence = std::any_of(own.begin(), own.end(), [&](const FenceGap& g) {
                    return std::any_of(fence_edges.begin(), fence_edges.end(),
                        [&](const auto& e) { return std::abs(e[0] - g.x) < 0.1f && std::abs(e[1] - g.y) < 0.1f; });
                });
                if (!on_fence) {
                    keep[i] = false;
                    ++lone_gates;
                    continue;
                }
                gaps.insert(gaps.end(), own.begin(), own.end());
            }
            m_lot_fence_slots[lot.id].clear();
            for (const FencePiece& piece : build_fences(*lot_arch, load_fence_posts(*lot.package), m_fence_styles, gaps)) {
                const int id = model_id(piece.model + "_cres");
                if (id < 0) {
                    ++fence_missing;
                    continue;
                }
                gfx::Mat4 local;
                std::copy(piece.transform, piece.transform + 16, local.m);
                m_lot_fence_slots[lot.id].push_back(out.size());
                out.push_back({id, to_view * lot.world * local});
                ++fence_pieces;
            }
        }
    }

    // Doors and windows that cut a wall, by (name, spot): a copy listed twice counts too.
    std::set<std::tuple<std::string, float, float, float>> cut_spots;
    for (size_t k = 0; k < openings.size(); ++k) {
        if (!cut[k]) continue;
        const LotObject& o = all[openings[k].owner].object;
        cut_spots.insert({lowercase(o.resource), o.position[0], o.position[1], o.position[2]});
    }
    auto was_cut = [&](const LotObject& o) { return cut_spots.contains({lowercase(o.resource), o.position[0], o.position[1], o.position[2]}); };
    // Tiles where doors stand (two-tile doors reach one tile along their +x),
    // with the newest door's instance; and every cut opening's tiles on both
    // sides of its wall, where curtains and blinds can hang.
    std::unordered_map<TileKey, uint32_t, TileKeyHash> door_tiles;
    std::unordered_set<TileKey, TileKeyHash> opening_tiles;
    for (size_t i = 0; i < all.size(); ++i) {
        const LotObject& o = all[i].object;
        if (!keep[i] || !is_opening_name(o.resource) || !was_cut(o)) continue;
        const float yaw = object_yaw(o), s = std::sin(yaw), c = std::cos(yaw);
        const int reach = lowercase(o.resource).find("twotile") != std::string::npos ? 1 : 0;
        for (int k = 0; k <= reach; ++k) {
            const float here[3] = {o.position[0] + k * c, o.position[1] + k * s, o.position[2]};
            const float across[3] = {here[0] + s, here[1] - c, here[2]};
            opening_tiles.insert(tile_of(here));
            opening_tiles.insert(tile_of(across));
            if (starts_with_ci(o.resource, "door")) {
                uint32_t& newest = door_tiles[tile_of(here)];
                newest = std::max(newest, all[i].instance);
            }
        }
    }

    std::vector<Pickable> pickables;
    std::vector<Door> doors;
    std::unordered_map<size_t, uint16_t> sim_ids;
    std::unordered_map<size_t, std::filesystem::path> sim_files;
    size_t wall_shadows = 0, wall_shadows_kept = 0;
    size_t placed = 0, missing = 0, ghosts = 0, sims = 0, sims_missing = 0, sims_unknown = 0;
    std::set<std::tuple<std::string, float, float, float, int>> placed_keys;
    std::set<std::filesystem::path> sims_placed;
    std::unordered_map<size_t, size_t> opening_content; // object (index into `all`) -> its instance
    // Objects that hang on walls (nothing near the floor): instance -> where, facing, and height span.
    struct Hanging {
        float x, y, z, yaw, low, high;
    };
    std::unordered_map<size_t, Hanging> hanging;
    std::unordered_map<size_t, Hanging> opening_place; // doors and windows, by instance
    // Tables by tile, newest instance on each, for chairs left on a table's tile.
    std::unordered_map<TileKey, uint32_t, TileKeyHash> newest_table;
    for (size_t j = 0; j < all.size(); ++j) {
        if (!keep[j] || !starts_with_ci(all[j].object.resource, "table")) continue;
        auto [it, added] = newest_table.emplace(tile_of(all[j].object.position), all[j].instance);
        if (!added) it->second = std::max(it->second, static_cast<uint32_t>(all[j].instance));
    }
    std::unordered_map<int16_t, SavedSpot> saved_spots;
    for (size_t i = 0; i < all.size(); ++i) {
        keep_responsive();
        if (!keep[i]) continue;
        const LotObject& o = all[i].object;
        // (Objects at the lot's corner are in inventory or held: nowhere.)
        if (o.kind != "cPerson" && (std::abs(o.position[0]) >= 0.01f || std::abs(o.position[1]) >= 0.01f)) {
            saved_spots[static_cast<int16_t>(all[i].instance)] = {o.position[0], o.position[1], o.position[2]};
        }
        if (o.kind == "cPerson" && all[i].character.empty()) {
            ++sims_unknown;
            continue;
        }
        if (!all[i].character.empty()) {
            if (!sims_placed.insert(all[i].character).second) continue;
            const int id = sim_model_id(all[i].character);
            if (id < 0) {
                ++sims_missing;
                continue;
            }
            const gfx::Mat4 local = gfx::Mat4::translation(o.position[0], o.position[1], o.position[2]) *
                gfx::Mat4::rotation(o.rotation[0], o.rotation[1], o.rotation[2], o.rotation[3]);
            out.push_back({id, to_view * lot.world * local});
            sim_ids[out.size() - 1] = static_cast<uint16_t>(all[i].instance);
            sim_files[out.size() - 1] = all[i].character;
            ++sims;
            continue;
        }
        if (o.resource.empty()) continue;
        // Objects at the lot's corner are in inventory or held by another object.
        if (std::abs(o.position[0]) < 0.01f && std::abs(o.position[1]) < 0.01f) continue;
        // The same object listed twice at one spot and facing is placed once.
        const int facing = static_cast<int>(std::lround(object_yaw(o) * 180.0f / 3.14159265f / 45.0f)) & 7;
        if (!placed_keys.insert({lowercase(o.resource), o.position[0], o.position[1], o.position[2], facing}).second) continue;
        const bool opening = is_opening_name(o.resource);
        // A door or window that cuts no wall was left behind when its wall went.
        if (opening && !is_gate_name(o.resource) && shape_of(o.resource) && !was_cut(o)) {
            ++ghosts;
            continue;
        }
        const TileKey tile = tile_of(o.position);
        // A chair on a table's tile, placed before the table, was left there when the table went in.
        if (starts_with_ci(o.resource, "chair")) {
            const auto table = newest_table.find(tile);
            const bool under = table != newest_table.end() && table->second > static_cast<uint32_t>(all[i].instance);
            if (under) {
                ++ghosts;
                continue;
            }
        }
        // Curtains and blinds with no window behind them were left when the window went.
        if (starts_with_ci(o.resource, "curtain") && !opening_tiles.contains(tile)) {
            ++ghosts;
            continue;
        }
        // Nothing stands in a doorway: an older object there was left when the door went in.
        if (!opening) {
            auto door = door_tiles.find(tile);
            if (door != door_tiles.end() && all[i].instance < door->second) {
                ++ghosts;
                continue;
            }
        }
        int id = model_id(o.resource + "_cres");
        if (id < 0) {
            ++missing;
            continue;
        }
        const gfx::Mat4 local = gfx::Mat4::translation(o.position[0], o.position[1], o.position[2]) *
            gfx::Mat4::rotation(o.rotation[0], o.rotation[1], o.rotation[2], o.rotation[3]);
        // Wall shadows show only against a wall.
        std::string error;
        float low = 1e9f, high = -1e9f;
        if (auto model = m_models.load(o.resource + "_cres", error)) {
            for (const ModelMesh& m : model->meshes) {
                if (lowercase(m.part).find("shadow") != std::string::npos) continue;
                for (size_t v = 2; v < m.vertices.size(); v += 8) low = std::min(low, m.vertices[v]), high = std::max(high, m.vertices[v]);
            }
            const auto cutout = cutouts.find(i);
            const std::string& mask = cutout != cutouts.end() ? cutout->second : std::string{};
            const Materials materials = saved_materials(o.resource, o.materials, *model);
            if (std::any_of(model->meshes.begin(), model->meshes.end(), [](const ModelMesh& m) { return is_wall_shadow(m.part); })) {
                const std::vector<bool> keep = wall_edges ? wall_shadows_to_keep(*model, local, *wall_edges)
                                                          : std::vector<bool>{};
                wall_shadows += keep.size();
                wall_shadows_kept += static_cast<size_t>(std::count(keep.begin(), keep.end(), true));
                const int variant = model_variant(o.resource + "_cres", keep, mask, materials);
                if (variant >= 0) id = variant;
            } else if (!mask.empty() || !materials.empty()) {
                const int variant = model_variant(o.resource + "_cres", {}, mask, materials);
                if (variant >= 0) id = variant;
            }
        }
        // What sits in another's slot shows as it was saved sitting there.
        gfx::Mat4 pose;
        if (slotted.contains(i)) {
            if (const auto model = m_models.load(o.resource + "_cres", error)) pose = saved_root_pose(o, *model);
        }
        out.push_back({id, to_view * lot.world * local * pose});
        ++placed;
        if (opening) {
            opening_content[i] = out.size() - 1;
            opening_place[out.size() - 1] = {o.position[0], o.position[1], o.position[2], object_yaw(o), low, high};
        } else if (low > 0.4f && low < high) {
            // Hung on a wall (paintings, mirrors, wall lamps, shelves): hides when its wall is cut.
            hanging[out.size() - 1] = {o.position[0], o.position[1], o.position[2], object_yaw(o), low, high};
        }
        if (!opening) pickables.push_back({out.size() - 1, o.resource, local, static_cast<uint16_t>(all[i].instance), pose});
        if (!m_lot_mailbox.contains(lot.id) && lowercase(o.resource).find("mailbox") != std::string::npos) m_lot_mailbox[lot.id] = out.size() - 1;
        // What Sims walk around. Stairs are walked over, from their foot to their head.
        if (lowercase(o.resource).find("staircase") != std::string::npos) {
            const bool straight = lowercase(o.resource).find("staircasestraight") != std::string::npos;
            walk_inputs.stairs.push_back({o.position[0], o.position[1], o.position[2], straight, straight ? object_yaw(o) : 0.0f});
        } else if (!opening) {
            if (const auto fp = footprint_of(o.resource + "_cres")) {
                LotWalkMap::Footprint f;
                f.min[0] = (*fp)[0], f.min[1] = (*fp)[1], f.max[0] = (*fp)[2], f.max[1] = (*fp)[3];
                std::copy(local.m, local.m + 16, f.transform);
                f.walked_over = LotWalkMap::walked_over(o.resource);
                walk_inputs.objects.push_back(f);
            }
        } else if (!starts_with_ci(o.resource, "window")) {
            // A door or gate joins the tile it stands on to the one across
            // its wall (two-tile doors reach one tile along their +x).
            const float yaw = object_yaw(o);
            const int reach = lowercase(o.resource).find("twotile") != std::string::npos ? 1 : 0;
            if (swings_open(o.resource))
                doors.push_back({out.size() - 1, o.resource, o.position[0], o.position[1], o.position[2], yaw, reach == 1, 0});
            LotWalkMap::add_passages(walk_inputs.passages, o.resource, o.position[0], o.position[1], o.position[2], yaw);
        }
    }
    // Each instance's floor, and where doors, windows and what hangs on walls
    // need a wall, for looking at one floor at a time and for walls down and cutaway.
    levels.content_level.assign(out.size(), -1);
    levels.content_spots.assign(out.size(), {});
    if (lot_arch && lot_arch->elevation.depth > 0) {
        const Array3D& elev = lot_arch->elevation;
        std::vector<bool> architecture(out.size(), false);
        for (const LotLevels::Piece& piece : levels.pieces) architecture[piece.content] = true;
        const gfx::Mat4 to_lot = (to_view * lot.world).inverse();
        for (size_t k = 0; k < out.size(); ++k) {
            if (architecture[k] || sim_ids.contains(k)) continue; // Sims move between floors: see show_lot_view()
            const gfx::Vec3 p = to_lot.project({out[k].world.m[12], out[k].world.m[13], out[k].world.m[14]});
            const int cx = std::clamp(static_cast<int>(p.x), 0, elev.width - 1), cy = std::clamp(static_cast<int>(p.y), 0, elev.height - 1);
            int level = 0;
            for (int l = 0; l < elev.depth; ++l) {
                if (elev.f32(l, cx, cy) <= p.z + 0.1f) level = l;
            }
            levels.content_level[k] = level;
        }
        auto floor_under = [&](int line, float x, float y) {
            const int level = std::clamp(wall_line_level(*lot_arch, static_cast<size_t>(line)), 0, elev.depth - 1);
            return elev.f32(level, std::clamp(static_cast<int>(x), 0, elev.width - 1), std::clamp(static_cast<int>(y), 0, elev.height - 1));
        };
        // A door or window shows only while its wall stands up to its top.
        for (const WallOpening& o : openings) {
            auto c = opening_content.find(o.owner);
            if (c == opening_content.end()) continue;
            const float mx = (o.a[0] + o.b[0]) / 2, my = (o.a[1] + o.b[1]) / 2;
            float t = 0;
            const int line = wall_line_through(*lot_arch, mx, my, (o.z0 + o.z1) / 2, t);
            if (line >= 0) levels.content_spots[c->second].push_back({line, t, std::min(o.z1 - floor_under(line, mx, my) - 0.1f, kWallHeight - 0.2f)});
        }
        // Doors and windows without a measured hole: found by where they stand
        // (in the wall, or with it half a tile behind them).
        size_t on_walls = 0;
        for (const auto& [k, h] : opening_place) {
            if (levels.content_spots[k].empty()) {
                const float s = std::sin(h.yaw), c = std::cos(h.yaw);
                for (const float back : {0.0f, 0.5f, -0.5f}) {
                    const float wx = h.x + s * back, wy = h.y - c * back;
                    float t = 0;
                    const int line = wall_line_through(*lot_arch, wx, wy, h.z + std::max(h.low, 0.0f) + 0.3f, t, 0.1f);
                    if (line < 0) continue;
                    const float top = h.high > h.low ? h.z + h.high : h.z + 2.0f;
                    levels.content_spots[k].push_back({line, t, std::min(top - floor_under(line, wx, wy) - 0.1f, kWallHeight - 0.2f)});
                    break;
                }
            }
            if (!levels.content_spots[k].empty()) ++on_walls;
        }
        log::info("Lot {}: {} of {} doors and windows placed on a wall line", lot.id, on_walls, opening_place.size());
        // Pictures, lamps, curtains and shelves on a wall show while it stands
        // up to their middle. The wall is behind them, half a tile back.
        for (const auto& [k, h] : hanging) {
            const float s = std::sin(h.yaw), c = std::cos(h.yaw);
            for (const float back : {0.5f, 0.0f}) {
                const float wx = h.x + s * back, wy = h.y - c * back;
                float t = 0;
                const int line = wall_line_through(*lot_arch, wx, wy, h.z + h.low, t, 0.1f);
                if (line < 0) continue;
                levels.content_spots[k].push_back({line, t, h.z + (h.low + h.high) / 2 - floor_under(line, wx, wy)});
                break;
            }
        }
    }
    m_lot_levels[lot.id] = std::move(levels);
    m_lot_walk_inputs[lot.id] = std::move(walk_inputs);
    m_lot_pickables[lot.id] = std::move(pickables);
    m_lot_saved_spots[lot.id] = std::move(saved_spots);
    m_lot_doors[lot.id] = std::move(doors);
    m_lot_sim_ids[lot.id] = std::move(sim_ids);
    m_lot_sim_files[lot.id] = std::move(sim_files);
    const size_t cut_count = static_cast<size_t>(std::count(cut.begin(), cut.end(), true));
    log::info("Lot {}: {} object records, {} not live ({} ghosts under another object's id), {} replaced, {} left-behind dropped; {} placed ({} in another object's slot), {} without a model, {} unreadable; "
              "{}/{} wall holes cut; {} Sims ({} unavailable, {} without a character file); {} fence pieces ({} without a model); {}/{} wall shadows against walls",
        lot.id, all.size(), dead, ghost_records, replaced, ghosts + lone_gates, placed, in_slots, missing, unreadable, cut_count, openings.size(), sims, sims_missing,
        sims_unknown, fence_pieces, fence_missing, wall_shadows_kept, wall_shadows);
    return out;
}

bool NeighborhoodView::architecture_pieces(const LotRecord& lot, const std::vector<WallOpening>& openings, std::vector<bool>& cut,
    LotLevels& levels)
{
    size_t roof_tris = 0;
    cut.assign(openings.size(), false);
    std::string error;
    auto arch = lot_architecture(lot, error);
    if (!arch) {
        log::warn("Lot {} floors and walls unavailable: {}", lot.id, error);
        return false;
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
    const auto floor_material = [&](const std::string& value) { return floor_material_name(value, catalog); };
    const auto wall_material = [&](const std::string& value) { return wall_material_name(value, catalog); };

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
    auto add_meshes = [&](Model& model, const std::vector<LotMesh>& meshes, const char* fallback, int depth_bias) {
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
    size_t floor_tris = 0, wall_tris = 0;
    // One piece of architecture as its own model; walls and floors are kept
    // for clicks: what stands behind them can't be clicked.
    auto add_piece = [&](const std::string& name, const std::vector<LotMesh>& meshes, const char* fallback, int depth_bias,
                         LotLevels::Piece::Kind kind, int level, int quadrant) {
        Model model;
        model.name = std::format("lot{}_{}", lot.id, name);
        add_meshes(model, meshes, fallback, depth_bias);
        if (model.meshes.empty()) return;
        LotLevels::Piece piece;
        piece.kind = kind;
        piece.level = level;
        piece.quadrant = quadrant;
        for (const ModelMesh& mesh : model.meshes) {
            for (uint32_t i : mesh.indices) {
                piece.solid.insert(piece.solid.end(), &mesh.vertices[static_cast<size_t>(i) * 8], &mesh.vertices[static_cast<size_t>(i) * 8] + 3);
            }
        }
        (kind == LotLevels::Piece::Floor ? floor_tris : wall_tris) += model.triangle_count();
        piece.model = m_model_renderer.add(model);
        levels.pieces.push_back(std::move(piece));
    };

    // Levels, their floors' heights, and which walls stand on each.
    const Array3D& elev = arch->elevation;
    const size_t lines = arch->wall_graph.lines.size();
    levels.ground = std::max(0, -arch->base_floor);
    levels.top = top_built_level(*arch);
    levels.center_x = static_cast<float>(elev.width - 1) / 2;
    levels.center_y = static_cast<float>(elev.height - 1) / 2;
    levels.floor_height.clear();
    for (int level = 0; level < elev.depth; ++level) {
        keep_responsive();
        levels.floor_height.push_back(elev.width > 0 && elev.height > 0 ? elev.f32(level, elev.width / 2, elev.height / 2) : 0.0f);
    }
    levels.line_level.resize(lines);
    std::vector<int32_t> line_type(lines);
    for (size_t i = 0; i < lines; ++i) {
        levels.line_level[i] = wall_line_level(*arch, i);
        line_type[i] = wall_line_type(*arch, i);
    }
    levels.down = walls_down_heights(*arch);
    for (int d = 0; d < LotLevels::kDirections; ++d) {
        float tx = 0, ty = 0;
        LotLevels::direction_vector(d, tx, ty);
        levels.cutaway[static_cast<size_t>(d)] = cutaway_heights(*arch, tx, ty);
    }

    for (int level = 0; level < elev.depth; ++level) {
        keep_responsive();
        // The street and sidewalk the lot comes with are left to the
        // neighborhood's roads, which run on past the lot.
        const bool ground = level == levels.ground;
        std::vector<LotMesh> floors = build_floors(*arch, [&](const std::string& value) {
            return ground && is_street_floor(value) ? std::string(kStreetFloor) : floor_material(value);
        }, level);
        std::erase_if(floors, [](const LotMesh& m) { return m.material == kStreetFloor; });
        add_piece(std::format("floor{}", level), floors, kFloorFallbackMaterial, 2, // floors sit over the lot's ground
            LotLevels::Piece::Floor, level, 0);
        // This level's walls (gables go with the roofs), whole or lowered.
        auto on_level = [&](size_t l) { return levels.line_level[l] == level && line_type[l] != WallLayer::Roof; };
        bool any = false, lowerable = false;
        for (size_t l = 0; l < lines; ++l) {
            any = any || on_level(l);
            lowerable = lowerable || (on_level(l) && is_lowerable_wall(*arch, l));
        }
        if (!any) continue;
        std::vector<bool> level_cut;
        constexpr WallHeights kWhole{}, kOut{0, 0};
        add_piece(std::format("walls{}", level),
            build_walls(*arch, wall_material, openings, &level_cut, [&](size_t l) { return on_level(l) ? kWhole : kOut; }),
            kWallFallbackMaterial, 0, LotLevels::Piece::WallsUp, level, 0);
        for (size_t k = 0; k < cut.size() && k < level_cut.size(); ++k) cut[k] = cut[k] || level_cut[k];
        // The other views of this level's walls; views that come out the same share a model.
        std::map<std::vector<float>, size_t> built; // heights on this level -> piece
        auto signature = [&](const std::vector<WallHeights>& heights) {
            std::vector<float> sig;
            for (size_t l = 0; l < lines; ++l) {
                if (!on_level(l)) continue;
                const WallHeights h = l < heights.size() ? heights[l] : kWhole;
                sig.push_back(h.from);
                sig.push_back(h.to);
            }
            return sig;
        };
        if (!levels.pieces.empty() && levels.pieces.back().kind == LotLevels::Piece::WallsUp && levels.pieces.back().level == level) {
            built[signature(std::vector<WallHeights>(lines))] = levels.pieces.size() - 1;
        }
        auto view = [&](const std::vector<WallHeights>& heights, LotLevels::Piece::Kind kind, int direction, const std::string& name) {
            const std::vector<float> sig = signature(heights);
            if (auto same = built.find(sig); same != built.end()) {
                LotLevels::Piece copy = levels.pieces[same->second];
                copy.kind = kind;
                copy.quadrant = direction;
                levels.pieces.push_back(std::move(copy));
                return;
            }
            const size_t before = levels.pieces.size();
            add_piece(name, build_walls(*arch, wall_material, openings, nullptr, [&](size_t l) {
                return on_level(l) ? (l < heights.size() ? heights[l] : kWhole) : kOut;
            }), kWallFallbackMaterial, 0, kind, level, direction);
            if (levels.pieces.size() > before) built[sig] = before;
        };
        if (lowerable) view(levels.down, LotLevels::Piece::WallsDown, 0, std::format("walls{}_down", level));
        else view(std::vector<WallHeights>(lines), LotLevels::Piece::WallsDown, 0, "");
        for (int d = 0; d < LotLevels::kDirections; ++d) {
            keep_responsive();
            view(levels.cutaway[static_cast<size_t>(d)], LotLevels::Piece::WallsCut, d, std::format("walls{}_cut{}", level, d));
        }
    }

    // Roofs: one style per lot, from the roof catalog; with the gables under
    // them, their own model so they can be hidden to look inside.
    Model roof_model;
    roof_model.name = std::format("lot{}_roofs", lot.id);
    add_meshes(roof_model, build_walls(*arch, wall_material, openings, nullptr, [&](size_t l) {
        return line_type[l] == WallLayer::Roof ? WallHeights{} : WallHeights{0, 0};
    }), kWallFallbackMaterial, 0);
    const RoofCollection roofs(arch->roofs, arch->elevation, arch->base_floor);
    if (roofs.size() > 0) {
        if (!m_roof_styles_loaded) {
            size_t failures = 0;
            m_roof_styles = load_roof_styles(m_resources, failures);
            m_roof_styles_loaded = true;
            log::info("Catalog: {} roof styles ({} unreadable)", m_roof_styles.size(), failures);
        }
        auto style = m_roof_styles.find(roofs.style());
        if (style == m_roof_styles.end()) style = m_roof_styles.find(kDefaultRoofStyle);
        if (style != m_roof_styles.end()) {
            LotMesh parts[4] = {{style->second.top, {}, {}}, {style->second.edges, {}, {}}, {style->second.trim, {}, {}},
                {style->second.under, {}, {}}};
            roofs.build(parts[0], parts[1], parts[2], parts[3]);
            for (const LotMesh& part : parts) {
                if (part.indices.empty()) continue;
                ModelMesh mesh;
                mesh.material.texture = part.material + "_txtr";
                for (float& d : mesh.material.diffuse) d = 0.8f;
                mesh.vertices = part.vertices;
                mesh.indices = part.indices;
                roof_tris += mesh.indices.size() / 3;
                roof_model.meshes.push_back(std::move(mesh));
            }
        } else {
            log::warn("Lot {}: roof style {:08X} unknown", lot.id, roofs.style());
        }
    }
    if (!roof_model.meshes.empty()) {
        LotLevels::Piece piece;
        piece.kind = LotLevels::Piece::Roof;
        piece.level = levels.top + 1;
        piece.model = m_model_renderer.add(roof_model);
        levels.pieces.push_back(std::move(piece));
    }
    log::info("Lot {}: {} levels (ground {}, top {}), {} architecture models, {} missing materials, {} floor, {} wall and {} roof triangles, "
              "{} wall segments, {} roofs, base level {}",
        lot.id, elev.depth, levels.ground, levels.top, levels.pieces.size(), missing, floor_tris, wall_tris, roof_tris, lines, roofs.size(),
        arch->base_floor);
    return !levels.pieces.empty();
}

void NeighborhoodView::unload_lot_contents()
{
    set_buy_mode(false);
    set_build_mode(false);
    m_walkers.clear();
    m_selected_sim = -1;
    m_hovered_sim = -1;
    m_plumbob_instance = SIZE_MAX;
    m_pie.reset();
    release_pie_head();
    m_walk_map = {};
    m_lot_terrain.clear();
    m_lot_cutout.reset();
    if (m_hidden_imposter < m_instances.size()) m_instances[m_hidden_imposter].visible = true;
    m_hidden_imposter = SIZE_MAX;
    if (m_lot_contents_start > 0 && m_lot_contents_start <= m_instances.size()) m_instances.resize(m_lot_contents_start);
    m_lot_contents_start = 0;
}

void NeighborhoodView::show_roofs(bool shown)
{
    if (shown) set_wall_mode(WallMode::Roof);
    else if (m_wall_mode == WallMode::Roof) set_wall_mode(WallMode::Up);
}

void NeighborhoodView::set_wall_mode(WallMode mode)
{
    m_wall_mode = mode;
    m_roofs_shown = mode == WallMode::Roof;
    show_lot_view();
}

void NeighborhoodView::set_view_level(int level)
{
    if (m_selected < 0) return;
    auto it = m_lot_levels.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (it == m_lot_levels.end() || it->second.levels() == 0) return;
    const LotLevels& levels = it->second;
    // From the lowest level to the one over the highest floor (for its roof);
    // in Build mode one more, to build on (made when first stepped onto).
    const int highest = build_mode() ? levels.top + 1 : levels.top;
    if (build_mode() && level > levels.levels() - 1 && level <= highest && level > m_view_level) add_build_level();
    level = std::clamp(level, 0, std::max(levels.ground, std::min(highest, levels.levels() - 1)));
    if (level == m_view_level) return;
    m_view_level = level;
    // The camera rises and falls with the floor.
    m_rig.set_target_height(m_lot_world.project({levels.center_x, levels.center_y, levels.floor_height[static_cast<size_t>(level)]}).y);
    show_lot_view();
}

int NeighborhoodView::camera_quadrant() const
{
    // The camera as seen from the lot's middle, in the lot's plan.
    if (m_selected < 0) return 0;
    auto it = m_lot_levels.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (it == m_lot_levels.end()) return 0;
    const gfx::Vec3 eye = m_lot_world.inverse().project(mirror(m_rig.camera().eye()));
    return LotLevels::direction_of(eye.x - it->second.center_x, eye.y - it->second.center_y);
}

void NeighborhoodView::show_lot_view()
{
    if (m_selected < 0 || m_lot_contents_start == 0) return;
    const int32_t id = m_lots[static_cast<size_t>(m_selected)].id;
    auto it = m_lot_levels.find(id);
    auto contents = m_lot_contents.find(id);
    if (it == m_lot_levels.end() || contents == m_lot_contents.end()) return;
    const size_t count = std::min(contents->second.size(), m_instances.size() - m_lot_contents_start);
    m_view_quadrant = camera_quadrant();
    it->second.apply(std::span(m_instances).subspan(m_lot_contents_start, count), m_view_level, m_wall_mode, m_view_quadrant,
                     &m_cut_hidden);
    m_lot_solid_triangles[id] = it->second.solid(m_view_level, m_wall_mode, m_view_quadrant);
    show_walkers();
}

void NeighborhoodView::show_walkers()
{
    // Sims on floors above the one looked at are hidden with that floor.
    for (const Walker& w : m_walkers) {
        if (w.instance < m_instances.size()) m_instances[w.instance].visible = !w.away && w.level <= m_view_level;
    }
}

bool NeighborhoodView::on_escape()
{
    if (m_pie) {
        m_pie.reset();
        return true;
    }
    if (m_buy_held) {
        cancel_purchase();
        return true;
    }
    if (holding_build_tool()) {
        drop_build_tool();
        return true;
    }
    if (m_selected < 0) return false;
    const int32_t was = m_lots[static_cast<size_t>(m_selected)].id;
    leave_lot();
    // Leaving a community lot the Sims went to: they go home.
    if (m_trip && m_trip->at == was) {
        log::info("{} goes home", m_trip->names);
        end_trip_visit();
        m_trip.reset();
    }
    return true;
}

bool NeighborhoodView::leave_lot()
{
    if (m_selected < 0) return false;
    if (m_lot_intro) {
        m_lot_intro = false;
        m_rig.end_shot();
        m_wall_mode = m_intro_wall_mode;
        m_roofs_shown = m_wall_mode == WallMode::Roof;
    }
    keep_lot_state();
    unload_lot_contents();
    m_selected = -1;
    set_camera_limits();
    m_rig.fly_to(m_saved_camera, true);
    set_highlights();
    return true;
}

std::string NeighborhoodView::status_text() const
{
    auto name_of = [this](int i) {
        const LotRecord& lot = m_lots[static_cast<size_t>(i)];
        return lot.name.empty() ? std::format("Lot {}", lot.id) : lot.name;
    };
    if (m_selected >= 0 && build_mode()) return name_of(m_selected) + "   " + build_status();
    if (m_selected >= 0 && buy_mode()) {
        const std::string buying = buy_status();
        return name_of(m_selected) + "   " + (buying.empty() ? std::string("Buy mode: pick an object from the catalog, or click one on the lot to move it") : buying);
    }
    if (m_selected >= 0) {
        const char* walk = m_walkers.empty() ? "" : m_selected_sim < 0 ? ", click a Sim to pick it" : ", click an object or a spot to go";
        std::string doing;
        if (m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size()) {
            const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
            if (!w.action.empty()) doing = std::format("   {}: {}", w.walking() ? "going to" : "ready to", w.action);
        }
        // The clock and speed are on the control panel.
        return name_of(m_selected) + doing +
            std::format("   (Esc: back, PgUp/PgDn: floor, Home/End: walls, R: {} roof, P/1/2/3: speed, H: +1 hour{})",
                m_roofs_shown ? "hide" : "show", walk);
    }
    if (m_selected < 0 && m_trip && m_trip->at == 0) {
        const std::string pick = std::format("{} is in a taxi: {}", m_trip->names,
            m_trip->returning ? "open the home lot to go home, or another community lot to go there"
                              : "open a community lot to go there, or the home lot to stay home");
        return m_hovered >= 0 ? name_of(m_hovered) + "   " + pick : pick;
    }
    if (m_hovered >= 0) return name_of(m_hovered) + "   (click to open)";
    return {};
}

void NeighborhoodView::handle_event(const SDL_Event& ev)
{
    if (pie_event(ev)) return;
    if (decoration_event(ev)) return;
    if (buy_event(ev)) return;
    if (build_event(ev)) return;
    // Any key or click skips the lot's fly-in.
    if (m_lot_intro) {
        if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_WHEEL) end_lot_intro();
        if (ev.type != SDL_EVENT_KEY_UP && ev.type != SDL_EVENT_MOUSE_BUTTON_UP) return;
    }
    switch (ev.type) {
    case SDL_EVENT_KEY_DOWN:
        // The animation lab's keys (F9-F12; F11 steps again while held).
        if ((!ev.key.repeat || ev.key.key == SDLK_F11) && lab_key(ev.key.key)) break;
        // R shows or hides the open lot's roofs, to see the Sims inside.
        if (ev.key.key == SDLK_R && !ev.key.repeat && m_selected >= 0) show_roofs(!m_roofs_shown);
        // Game speed, as in the game: P (or 0) pauses, 1-3 run; H skips an hour.
        if (m_selected >= 0 && !ev.key.repeat) {
            if (ev.key.key == SDLK_P || ev.key.key == SDLK_0) m_clock.set_speed(m_clock.speed() == 0 ? 1 : 0);
            if (ev.key.key == SDLK_1) m_clock.set_speed(1);
            if (ev.key.key == SDLK_2) m_clock.set_speed(2);
            if (ev.key.key == SDLK_3) m_clock.set_speed(3);
        }
        if (m_selected >= 0 && ev.key.key == SDLK_H) m_clock.skip_hours(1);
        // The game's camera keys.
        switch (ev.key.key) {
        case SDLK_COMMA: if (!ev.key.repeat) m_rig.rotate_quarter(-1); break;
        case SDLK_PERIOD: if (!ev.key.repeat) m_rig.rotate_quarter(1); break;
        case SDLK_Z: case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS: m_rig.zoom(1); break;
        case SDLK_X: case SDLK_MINUS: case SDLK_KP_MINUS: m_rig.zoom(-1); break;
        case SDLK_T: m_rig.top_view(); break;
        case SDLK_G: m_rig.angled_view(); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: center_on_sim(); break;
        case SDLK_PAGEUP: set_view_level(m_view_level + 1); break;
        case SDLK_PAGEDOWN: set_view_level(m_view_level - 1); break;
        // Home and End step through walls down, cutaway, up and roof.
        case SDLK_HOME: if (m_selected >= 0) set_wall_mode(static_cast<WallMode>(std::min(static_cast<int>(m_wall_mode) + 1, static_cast<int>(WallMode::Roof)))); break;
        case SDLK_END: if (m_selected >= 0) set_wall_mode(static_cast<WallMode>(std::max(static_cast<int>(m_wall_mode) - 1, 0))); break;
        default: break;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (ev.button.button == SDL_BUTTON_LEFT) {
            m_rotating = true;
            m_drag = 0;
        }
        // Right-drag pans; middle-drag, or Ctrl with the right button, turns and tilts.
        if (ev.button.button == SDL_BUTTON_MIDDLE || (ev.button.button == SDL_BUTTON_RIGHT && (SDL_GetModState() & SDL_KMOD_CTRL))) {
            m_orbiting = true;
        } else if (ev.button.button == SDL_BUTTON_RIGHT) {
            m_panning = true;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ev.button.button == SDL_BUTTON_LEFT) {
            m_rotating = false;
            // A click (not a drag) picks or sends a Sim in the lot view, or opens a lot.
            bool handled = false;
            if (m_drag < 5 && m_selected >= 0) {
                if (SDL_Window* win = SDL_GetWindowFromID(ev.button.windowID)) {
                    int ww = 0, wh = 0;
                    SDL_GetWindowSize(win, &ww, &wh);
                    if (ww > 0 && wh > 0) handled = click_in_lot(ev.button.x / ww, ev.button.y / wh);
                }
            }
            // Carrying a new lot from the bin: a click puts it down.
            if (!handled && m_drag < 5 && m_selected < 0 && m_placing) {
                place_lot_click();
                handled = true;
            }
            if (!handled && m_drag < 5 && m_hovered >= 0 && m_hovered != m_selected) {
                if (m_lot_click && m_selected < 0) m_lot_click(m_lots[static_cast<size_t>(m_hovered)].id);
                else select_lot(m_hovered);
            }
        }
        if (ev.button.button == SDL_BUTTON_RIGHT || ev.button.button == SDL_BUTTON_MIDDLE) {
            if (m_panning) m_rig.end_drag();
            m_panning = m_orbiting = false;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION: {
        int ww = 0, wh = 0;
        if (SDL_Window* win = SDL_GetWindowFromID(ev.motion.windowID)) {
            SDL_GetWindowSize(win, &ww, &wh);
            if (ww > 0 && wh > 0) {
                const int hovered = pick_lot(ev.motion.x / ww, ev.motion.y / wh);
                if (hovered != m_hovered) {
                    m_hovered = hovered;
                    set_highlights();
                }
                hover_sim(m_selected >= 0 && !m_walkers.empty() ? walker_at(ev.motion.x / ww, ev.motion.y / wh) : -1);
                if (m_placing) update_lot_site(ev.motion.x / ww, ev.motion.y / wh);
            }
        }
        if (m_rotating) m_drag += std::fabs(ev.motion.xrel) + std::fabs(ev.motion.yrel);
        // Left-drag turns the neighborhood; in a lot the left button is for Sims and objects.
        if (m_orbiting || (m_rotating && m_drag >= 5 && m_selected < 0)) m_rig.drag_orbit(ev.motion.xrel, ev.motion.yrel);
        else if (m_panning) m_rig.drag_pan(ev.motion.xrel, ev.motion.yrel, static_cast<float>(wh));
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        m_rig.zoom(ev.wheel.y);
        break;
    default:
        break;
    }
}

void NeighborhoodView::update(double dt)
{
    // Time runs in live mode only (a lot is open).
    // (The animation lab can hold time still, step it or slow it.)
    lab_update();
    // (And it stands still while the player is asked something.)
    // (A sweep has no player: it buys one unit and goes on.)
    if (m_sweep && !m_sweep_done && food_request()) answer_food(1);
    // (Nor has a run of the animation lab that is only written down: the
    // first button, once it has been up for a moment.)
    const bool question_up = question().has_value();
    m_asked_for = question_up ? m_asked_for + dt : 0;
    if (question_up && ((m_sweep && !m_sweep_done) || (m_lab_log.is_open() && m_asked_for > 3))) answer_question(0);
    const bool asked = food_request().has_value() || question().has_value();
    const double sim_dt = lab_time_step(m_selected >= 0 && !asked ? m_clock.advance(dt) : 0.0);
    const double minutes = m_selected >= 0 && !asked ? dt * GameClock::kMinutesPerSecond[m_clock.speed()] / 60.0 : 0.0;
    sweep_update(sim_dt);
    // A lot has the game's day and night; the neighbourhood has its own light.
    m_lighting = m_selected >= 0 ? gfx::lighting_at(m_clock.hour()) : gfx::neighborhood_lighting();
    move_walkers(sim_dt);
    advance_activities(sim_dt, minutes);
    update_script_graphics();
    update_wants(minutes);
    // (Before the queues are run: its Get Out, queued as it starts, comes
    // before the script goes on, or that would send another taxi.)
    if (!m_to_arrive.empty() && m_selected >= 0 && !m_walkers.empty()) arrive_by_taxi();
    run_action_queues();
    update_arrivals();
    if (!m_shopping_home.empty() && m_arrivals.empty() && m_selected >= 0 && !m_walkers.empty()) bring_in_shopping();
    if (!m_trip_leaving) m_trip_leaving = trip_driven_off();
    if (m_trip_leaving) {
        const int16_t sim = *m_trip_leaving;
        m_trip_leaving.reset();
        start_trip(sim);
    }
    update_doors();
    animate_objects(sim_dt);
    update_script_lights(dt);
    // (Movies keep their own time, as their sound does, and stand while paused.)
    if (sim_dt > 0) m_broadcasts.update(dt);
    ride_along(sim_dt);
    end_overlays();
    animate_sims(sim_dt);
    if (m_selected_sim >= 0) m_plumbob_spin += static_cast<float>(dt) * 1.6f;
    place_plumbob();
    update_lot_plumbobs(dt);
    update_hood_effects(dt);
    update_lot_effects(sim_dt);
    // The camera: held keys, the screen's edge, and gliding to where it's headed.
    const bool* keys = SDL_GetKeyboardState(nullptr);
    CameraRig::Drive drive;
    if (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT]) drive.right -= 1;
    if (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT]) drive.right += 1;
    if (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP]) drive.forward += 1;
    if (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN]) drive.forward -= 1;
    if (keys[SDL_SCANCODE_Q]) drive.turn += 1;
    if (keys[SDL_SCANCODE_E]) drive.turn -= 1;
    drive.fast = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
    // The mouse at the window's edge scrolls, while the window is in use (and
    // Edge Scrolling is on in the options).
    SDL_Window* focus = SDL_GetMouseFocus();
    if (m_edge_scrolling && focus && focus == SDL_GetKeyboardFocus() && !m_panning && !m_orbiting && !m_rotating) {
        int ww = 0, wh = 0;
        float mx = 0, my = 0;
        SDL_GetWindowSize(focus, &ww, &wh);
        SDL_GetMouseState(&mx, &my);
        constexpr float kEdge = 3;
        if (ww > 0 && wh > 0) {
            if (mx <= kEdge) drive.right -= 1;
            else if (mx >= static_cast<float>(ww) - 1 - kEdge) drive.right += 1;
            if (my <= kEdge) drive.forward += 1;
            else if (my >= static_cast<float>(wh) - 1 - kEdge) drive.forward -= 1;
        }
    }
    drive.right = std::clamp(drive.right, -1.0f, 1.0f);
    drive.forward = std::clamp(drive.forward, -1.0f, 1.0f);
    if (m_lot_intro) drive = {};
    m_rig.update(static_cast<float>(dt), drive);
    if (m_lot_intro && !m_rig.in_shot()) end_lot_intro();
    m_camera = m_rig.camera();
    if (m_buy_held) update_purchase(); // the floor under the mouse moves with the camera
    update_lot_previews();
    // A new lot being carried stays under the mouse as the camera moves.
    if (m_placing && !m_site_held && m_selected < 0) update_lot_site(m_site_mouse.first, m_site_mouse.second);
    // Cutaway follows the camera round the lot.
    if (m_selected >= 0) {
        if (m_wall_mode == WallMode::Cutaway && camera_quadrant() != m_view_quadrant) show_lot_view();
        else show_walkers();
    }
}

void NeighborhoodView::draw(int width, int height)
{
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(m_lighting.sky.x, m_lighting.sky.y, m_lighting.sky.z, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    const float aspect = height > 0 ? static_cast<float>(width) / height : 1.0f;
    gfx::Mat4 flip;
    flip.m[10] = -1;
    const gfx::Mat4 vp = m_camera.projection(aspect) * m_camera.view() * flip;
    m_lab_vp = vp;
    m_inverse_vp = vp.inverse();
    const gfx::Lighting& light = m_lighting;
    // At night lamps light what is near them.
    m_lamp_grid.set(scene_lamps());
    const gfx::LampGrid* const lamps = &m_lamp_grid;
    cut_out_lots();
    m_terrain.draw_ground(vp, light, lamps);
    if (m_selected >= 0) m_lot_terrain.draw_ground(vp, m_lot_world, light, lamps);
    // The neighbours first: glass on the lot writes no depth, so whatever is
    // drawn after it would cover it, though it stands behind.
    draw_lot_previews(vp, lamps, false);
    m_model_renderer.draw(vp, m_instances, light, lamps);
    if (m_selected < 0 && !m_lot_plumbobs.empty()) m_model_renderer.draw(vp, m_lot_plumbobs, light, lamps);
    if (m_selected < 0 && !m_lot_ghost.empty()) m_model_renderer.draw(vp, m_lot_ghost, light, lamps);
    if (m_selected < 0 && !m_deco_ghost.empty()) m_model_renderer.draw(vp, m_deco_ghost, light, lamps);
    draw_hood_effects(vp, false);
    draw_lot_effects(vp, false);
    draw_purchase(vp, light, lamps);
    draw_build_preview(vp, light, lamps);
    draw_lot_previews(vp, lamps, true);
    draw_lot_mirrors(vp, width, height, lamps);
    if (m_selected >= 0) m_lot_terrain.draw_water(vp, m_lot_world, mirror(m_camera.eye()), light, static_cast<float>(m_animation_time));
    m_terrain.draw_water(vp, mirror(m_camera.eye()), light);
    draw_hood_effects(vp, true);
    draw_lot_effects(vp, true);
    draw_mosaics(vp, width, height);
    // Build mode's marks that show through what stands over them.
    gl::Clear(gl::DEPTH_BUFFER_BIT);
    draw_build_overlay(vp, light, lamps);
}

std::optional<std::array<float, 4>> NeighborhoodView::footprint_of(const std::string& cres_name)
{
    if (auto it = m_footprints.find(cres_name); it != m_footprints.end()) return it->second;
    std::optional<std::array<float, 4>> out;
    std::string error;
    if (auto model = m_models.load(cres_name, error)) {
        // What stands on the floor: the parts within reach of it, leaving out
        // shadows (flat or upright, all drawn see-through and black).
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f}, top = -1e9f;
        bool any = false;
        for (const ModelMesh& mesh : model->meshes) {
            const auto& mt = mesh.material;
            const bool dark = mt.diffuse[0] < 0.05f && mt.diffuse[1] < 0.05f && mt.diffuse[2] < 0.05f;
            if (lowercase(mesh.part).find("shadow") != std::string::npos || (mt.blend != ModelMaterial::Blend::None && dark)) continue;
            for (uint32_t i : mesh.indices) {
                const float* v = &mesh.vertices[static_cast<size_t>(i) * 8];
                top = std::max(top, v[2]);
                if (v[2] > 0.6f || v[2] < -0.1f) continue;
                any = true;
                for (int a = 0; a < 2; ++a) {
                    lo[a] = std::min(lo[a], v[a]);
                    hi[a] = std::max(hi[a], v[a]);
                }
            }
        }
        // Rugs and other flat things are walked over, and so is what has no
        // width or no depth near the floor (a wall lamp's backplate: it took
        // the tile in front of a toilet, so the Sim couldn't get to it).
        constexpr float kThin = 0.05f;
        if (any && top > 0.1f && hi[0] - lo[0] > kThin && hi[1] - lo[1] > kThin) out = std::array<float, 4>{lo[0], lo[1], hi[0], hi[1]};
    }
    m_footprints[cres_name] = out;
    return out;
}

void NeighborhoodView::set_up_walkers(const LotRecord& lot)
{
    m_walkers.clear();
    m_selected_sim = -1;
    m_hovered_sim = -1;
    std::string error;
    auto arch = lot_architecture(lot, error);
    if (!arch) return;
    const auto inputs = m_lot_walk_inputs.find(lot.id);
    m_walk_map = inputs == m_lot_walk_inputs.end()
        ? LotWalkMap(*arch, {}, {})
        : LotWalkMap(*arch, inputs->second.objects, inputs->second.passages, inputs->second.stairs);
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    for (size_t i = m_lot_contents_start; i < m_instances.size(); ++i) {
        auto sim = m_animated_sims.find(m_instances[i].model);
        if (sim == m_animated_sims.end()) continue;
        const gfx::Mat4 local = to_lot * m_instances[i].world;
        Walker w;
        w.instance = i;
        w.model = m_instances[i].model;
        w.x = local.m[12];
        w.y = local.m[13];
        w.z = local.m[14];
        w.yaw = std::atan2(local.m[1], local.m[0]);
        w.level = m_walk_map.level_at(w.x, w.y, w.z);
        if (auto ids = m_lot_sim_ids.find(lot.id); ids != m_lot_sim_ids.end()) {
            if (auto id = ids->second.find(i - m_lot_contents_start); id != ids->second.end()) w.object_id = id->second;
        }
        if (auto files = m_lot_sim_files.find(lot.id); files != m_lot_sim_files.end()) {
            if (auto f = files->second.find(i - m_lot_contents_start); f != files->second.end()) w.character = f->second;
        }
        m_walkers.push_back(std::move(w));
    }
    // Room for the Sims scripts bring onto the lot (a shop's clerk), made
    // while the walkers are gone through: adding one mustn't move the rest.
    m_walkers.reserve(m_walkers.size() + kBroughtSims);
    size_t walkable = 0;
    for (int l = 0; l < m_walk_map.levels(); ++l) {
        for (int x = 0; x < m_walk_map.width(); ++x) {
            for (int y = 0; y < m_walk_map.height(); ++y) walkable += m_walk_map.walkable(l, x, y) ? 1 : 0;
        }
    }
    const bool kept = m_lot_states.contains(lot.id);
    load_vm_objects(lot);
    if (!kept) start_live_mode(lot);
    // A family moved in from the bin has no saved state on the lot yet, but
    // it is the household: its Sims can be picked.
    if (auto residents = m_lot_residents.find(lot.id); residents != m_lot_residents.end() && !kept) {
        for (Walker& w : m_walkers) {
            const size_t k = w.instance - m_lot_contents_start;
            if (std::find(residents->second.begin(), residents->second.end(), k) == residents->second.end()) continue;
            w.household = true;
            if (w.motives_known) continue;
            // New to the lot, with no saved needs: they arrive as a new family
            // does in the game, rested and fed but wanting company and fun
            // (the game's motive numbers, -100 to 100).
            w.motives = {};
            w.motives[5] = 80;  // energy
            w.motives[6] = 70;  // comfort
            w.motives[7] = 60;  // hunger
            w.motives[8] = 80;  // hygiene
            w.motives[9] = 70;  // bladder
            w.motives[13] = 50; // environment
            w.motives[14] = 40; // social
            w.motives[15] = 50; // fun
            float mood = 0;
            for (int m : {5, 6, 7, 8, 9, 13, 14, 15}) mood += w.motives[static_cast<size_t>(m)];
            w.motives[3] = mood / 8; // overall mood
            // (One on a trip has those it set off with.)
            if (const MovingSim* moved = resident_sim(w); moved && moved->motives) w.motives = *moved->motives;
            w.motives_known = true;
        }
        // With no saved object on the lot, each is made a person object
        // for the scripts, from its Sim description (or, for a Sim just
        // made, what Create a Sim chose): its wants, fears and needs run on it.
        for (Walker& w : m_walkers) {
            const MovingSim* moved = resident_sim(w);
            if (!moved || !moved->guid || m_vm_objects.contains(static_cast<int16_t>(w.object_id))) continue;
            int16_t id = 1;
            for (const auto& [other, o] : m_vm_objects) id = std::max<int16_t>(id, static_cast<int16_t>(other + 1));
            VmObject o;
            o.id = id;
            o.guid = moved->guid;
            o.person = true;
            o.person_data = moved->person_data;
            for (const auto& [hood, people] : m_person_data) {
                if (auto p = people.find(moved->guid); p != people.end()) o.person_data = p->second;
            }
            if (o.person_data.size() < 256) o.person_data.resize(256, 0);
            if (const ObjectDefinition* def = m_definitions.find(moved->guid)) {
                o.definition = def->fields;
                o.private_group = def->group;
                o.semi_group = m_behaviors.semi_global_group(def->group);
                o.definition_instance = def->instance;
            }
            if (o.definition[9] == 0) o.definition[9] = 2; // a person
            if (!o.semi_group) o.semi_group = group_hash("PersonGlobals"); // as its character file names: a script can ask it to walk away
            for (const auto& [other, s] : m_vm_objects) {
                o.data.assign(s.data.size(), 0);
                break;
            }
            start_object_data(o);
            number_person(o);
            o.motives = w.motives;
            o.motives_known = w.motives_known;
            w.object_id = static_cast<uint16_t>(id);
            m_vm.object_ids.insert(std::upper_bound(m_vm.object_ids.begin(), m_vm.object_ids.end(), id), id);
            m_vm_objects.emplace(id, std::move(o));
            log::info("Lot {}: {} joins the lot's scripts as object {}", lot.id,
                !moved->first_name.empty() ? moved->first_name : moved->character.stem().string(), id);
        }
    }
    // The plumbob shown over the picked Sim.
    if (!m_walkers.empty()) {
        if (load_plumbob()) {
            gfx::ModelInstance bob;
            bob.model = m_plumbob_model;
            bob.visible = false;
            bob.glow = 1; // the plumbob shines by itself, as in the game
            m_plumbob_instance = m_instances.size();
            m_instances.push_back(bob);
        }
    }
    log::info("Lot {}: {} Sims can walk; {} walkable tiles, {} objects in the way, {} doors, {} flights of stairs", lot.id,
        m_walkers.size(), walkable, inputs == m_lot_walk_inputs.end() ? 0 : inputs->second.objects.size(),
        inputs == m_lot_walk_inputs.end() ? 0 : inputs->second.passages.size(), m_walk_map.flights().size());
}

const MovingSim* NeighborhoodView::resident_sim(const Walker& w) const
{
    if (m_selected < 0 || w.instance < m_lot_contents_start) return nullptr;
    auto lot = m_resident_sims.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (lot == m_resident_sims.end()) return nullptr;
    auto it = lot->second.find(w.instance - m_lot_contents_start);
    return it == lot->second.end() ? nullptr : &it->second;
}

std::filesystem::path NeighborhoodView::resident_key(const Walker& w) const
{
    const MovingSim* moved = resident_sim(w);
    return std::format("new sim {:08X}", moved ? moved->guid : 0u);
}

void NeighborhoodView::place_walker(const Walker& w)
{
    m_instances[w.instance].world = m_lot_world * gfx::Mat4::translation(w.x, w.y, w.z) * gfx::Mat4::rotation_z(w.yaw);
}

void NeighborhoodView::center_on_sim()
{
    if (m_selected < 0 || m_selected_sim < 0 || static_cast<size_t>(m_selected_sim) >= m_walkers.size()) return;
    const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
    set_view_level(w.level);
    if (w.instance < m_instances.size()) {
        const gfx::Mat4& m = m_instances[w.instance].world;
        m_rig.look_at(mirror({m.m[12], m.m[13], m.m[14]}));
    }
}

void NeighborhoodView::set_camera_limits()
{
    CameraRig::Limits limits;
    if (m_selected >= 0 && static_cast<size_t>(m_selected) < m_lots.size()) {
        // In a lot the camera stays over the lot, and zooms in close enough to see its Sims.
        const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
        const float size = std::max(lot.x1 - lot.x0, lot.y1 - lot.y0);
        const float margin = NeighborhoodTerrain::kGridSize * 2;
        const gfx::Vec3 a = mirror({lot.x0, 0, lot.y0}), b = mirror({lot.x1, 0, lot.y1});
        limits.min_distance = 6;
        limits.max_distance = size * 2.5f + 60;
        limits.near_pitch = 0.42f;
        limits.far_pitch = 1.0f;
        limits.min_x = std::min(a.x, b.x) - margin, limits.max_x = std::max(a.x, b.x) + margin;
        limits.min_z = std::min(a.z, b.z) - margin, limits.max_z = std::max(a.z, b.z) + margin;
    } else {
        const float extent = std::max(m_terrain.extent(), 100.0f);
        const gfx::Vec3 c = mirror(m_terrain.center());
        limits.min_distance = 60;
        limits.max_distance = extent * 2.5f;
        limits.near_pitch = 0.5f;
        limits.far_pitch = 1.1f;
        limits.min_x = c.x - extent * 0.75f, limits.max_x = c.x + extent * 0.75f;
        limits.min_z = c.z - extent * 0.75f, limits.max_z = c.z + extent * 0.75f;
    }
    m_rig.set_limits(limits);
}

bool NeighborhoodView::pick_first_sim_if_none()
{
    if (m_selected_sim >= 0) return true;
    if (m_walkers.empty()) return false;
    select_sim(0);
    return true;
}

void NeighborhoodView::select_sim(int index)
{
    m_selected_sim = index;
    place_plumbob();
}

void NeighborhoodView::place_plumbob()
{
    if (m_plumbob_instance >= m_instances.size()) return;
    gfx::ModelInstance& bob = m_instances[m_plumbob_instance];
    bob.visible = m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size() &&
        m_walkers[static_cast<size_t>(m_selected_sim)].level <= m_view_level;
    if (!bob.visible) return;
    const Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];
    const auto sim = m_animated_sims.find(w.model);
    const float head = sim == m_animated_sims.end() ? 1.7f : w.activity ? sim->second.posed_top : sim->second.height;
    // Floating a little over the head, bobbing gently.
    const float z = w.z + head + 0.15f - m_plumbob_base + 0.04f * std::sin(m_plumbob_spin * 1.3f);
    float x = w.x, y = w.y;
    if (w.activity && w.activity->animation && sim != m_animated_sims.end()) {
        // Over where the animation has put the Sim (on the chair, in the bed).
        RootPlacement root = root_placement(sim->second.rig.skeleton, *w.activity->animation,
            static_cast<float>(std::min(w.activity->time, static_cast<double>(w.activity->animation->seconds())) / Animation::kSecondsPerTick));
        if (w.activity->mirrored) root = mirrored(root);
        const gfx::Vec3 at = (m_lot_world.inverse() * m_instances[w.instance].world).project({root.x, root.y, 0});
        x = at.x;
        y = at.y;
    }
    bob.world = m_lot_world * gfx::Mat4::translation(x, y, z) * gfx::Mat4::rotation_z(m_plumbob_spin) *
                gfx::Mat4::translation(-m_plumbob_middle.x, -m_plumbob_middle.y, 0);
}

int NeighborhoodView::walker_at(float nx, float ny) const
{
    // The cursor's ray in lot space.
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));

    // A Sim: a standing column about 1.7 high and 0.3 around.
    int hit = -1;
    float hit_t = 2;
    for (size_t k = 0; k < m_walkers.size(); ++k) {
        const Walker& w = m_walkers[k];
        if (std::abs(b.z - a.z) < 1e-6f) continue;
        float t0 = (w.z - a.z) / (b.z - a.z), t1 = (w.z + 1.7f - a.z) / (b.z - a.z);
        if (t0 > t1) std::swap(t0, t1);
        t0 = std::max(t0, 0.0f);
        t1 = std::min(t1, 1.0f);
        if (t0 > t1) continue;
        // Nearest point to the Sim's axis, seen from above, within that span.
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len2 = dx * dx + dy * dy;
        float t = len2 > 1e-9f ? ((w.x - a.x) * dx + (w.y - a.y) * dy) / len2 : t0;
        t = std::clamp(t, t0, t1);
        const float px = a.x + dx * t - w.x, py = a.y + dy * t - w.y;
        if (px * px + py * py < 0.3f * 0.3f && t < hit_t) {
            hit = static_cast<int>(k);
            hit_t = t;
        }
    }
    return hit;
}

void NeighborhoodView::hover_sim(int index)
{
    if (index == m_hovered_sim) return;
    // Lit up while the cursor is over them, as in the game.
    if (m_hovered_sim >= 0 && static_cast<size_t>(m_hovered_sim) < m_walkers.size())
        m_instances[m_walkers[static_cast<size_t>(m_hovered_sim)].instance].highlight = 0;
    m_hovered_sim = index;
    if (index >= 0 && static_cast<size_t>(index) < m_walkers.size()) m_instances[m_walkers[static_cast<size_t>(index)].instance].highlight = 0.35f;
}

bool NeighborhoodView::click_in_lot(float nx, float ny)
{
    if (m_walkers.empty()) return false;
    const float cx = nx * 2 - 1, cy = 1 - ny * 2;
    const gfx::Mat4 to_lot = m_lot_world.inverse();
    const gfx::Vec3 a = to_lot.project(m_inverse_vp.project({cx, cy, -1}));
    const gfx::Vec3 b = to_lot.project(m_inverse_vp.project({cx, cy, 1}));
    const int hit = walker_at(nx, ny);
    if (hit >= 0) {
        // Another Sim, with one picked: its socials.
        if (m_selected_sim >= 0 && hit != m_selected_sim && open_social_menu(hit, nx, ny)) return true;
        // Only the household's own Sims can be picked, as in the game.
        if (!m_walkers[static_cast<size_t>(hit)].household) {
            log::info("That Sim is a visitor and can't be picked");
            return true;
        }
        select_sim(hit);
        return true;
    }

    if (m_selected_sim < 0) return false;
    Walker& w = m_walkers[static_cast<size_t>(m_selected_sim)];

    // An object with things to do: its pie menu.
    if (const int object = pick_object(a, b); object >= 0) {
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        const auto sim = m_animated_sims.find(w.model);
        const char age = sim == m_animated_sims.end() ? 'a' : sim->second.rig.age;
        const Pickable& picked = pickables[static_cast<size_t>(object)];
        const auto entries = menu_of(picked, age);
        if (!entries.empty()) {
            // Each entry's check script, run as the game would: the Sim
            // asking, the object as the stack object, in the object's code.
            // Entries sharing a name show once, offered if any of them is.
            PieMenu pie{nx, ny, {}, {}, {}, {}, static_cast<size_t>(object)};
            auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
            auto owner = m_vm_objects.find(static_cast<int16_t>(picked.object_id));
            set_script_globals();
            size_t offered = 0, rejected = 0, unknown = 0;
            std::map<std::string, size_t> why;
            if (me == m_vm_objects.end() || owner == m_vm_objects.end()) {
                log::debug("No script state for {} (Sim id {}, object id {}, {} known)", picked.resource, w.object_id, picked.object_id,
                    m_vm_objects.size());
            }
            for (const MenuEntry& e : entries) {
                bool no = false;
                m_vm.action_strings.clear();
                if (e.guard && me != m_vm_objects.end() && owner != m_vm_objects.end() && owner->second.guid) {
                    VmObject asking = me->second; // checks don't keep what they change
                    // A check may say the entry is only for scripts to push
                    // (the asking Sim's object data 50, "hide interaction"):
                    // it isn't on the menu then.
                    constexpr size_t kHideInteraction = 50;
                    if (asking.data.size() > kHideInteraction) asking.data[kHideInteraction] = 0;
                    const auto r = m_vm.run(e.guard, asking, owner->second, owner->second.id);
                    if (asking.data.size() > kHideInteraction && asking.data[kHideInteraction] != 0) continue;
                    no = r == SimAntics::Result::False;
                    if (r == SimAntics::Result::Unknown) {
                        ++unknown;
                        ++why[m_vm.unknown_reason()];
                    }
                }
                if (e.named_by_check && m_vm.action_strings.empty()) continue;
                (no ? rejected : offered) += 1;
                // A check that offered entries by name (the fridge's foods):
                // each is an item of its own, with what it's about.
                if (!no && !m_vm.action_strings.empty()) {
                    for (const SimAntics::ActionString& s : m_vm.action_strings) {
                        std::string name = offered_name(s, static_cast<int16_t>(w.object_id));
                        if (std::find(pie.items.begin(), pie.items.end(), name) != pie.items.end()) continue;
                        pie.items.push_back(std::move(name));
                        pie.rejected.push_back(false);
                        pie.actions.push_back(e.action);
                        pie.args.emplace_back(s.args.begin(), s.args.end());
                    }
                    continue;
                }
                const auto same = std::find(pie.items.begin(), pie.items.end(), e.name);
                if (same == pie.items.end()) {
                    pie.items.push_back(e.name);
                    pie.rejected.push_back(no);
                    pie.actions.push_back(e.action);
                    pie.args.emplace_back();
                } else if (!no) {
                    const size_t k = static_cast<size_t>(same - pie.items.begin());
                    if (pie.rejected[k]) pie.actions[k] = e.action; // the entry that is offered
                    pie.rejected[k] = false;
                }
            }
            std::string reasons;
            for (const auto& [r, n] : why) reasons += std::format("; {}x {}", n, r);
            log::info("Pie menu for {}: {} entries, {} rejected by the game's checks, {} checks undecided{}", picked.resource,
                entries.size(), rejected, unknown, reasons);
            m_pie = std::move(pie);
            return true;
        }
    }

    // The floor under the picked Sim: send it there.
    const auto sim = m_animated_sims.find(w.model);
    if (sim == m_animated_sims.end() || !sim->second.walk || std::abs(b.z - a.z) < 1e-6f) return false;
    // The highest floor the ray meets: each level's floor height, found
    // where the ray crosses it (twice over, as floors can slope).
    int goal_level = -1;
    LotWalkMap::Point goal{0, 0};
    for (int level = std::min(m_walk_map.levels() - 1, m_view_level); level >= m_walk_map.ground_level() && goal_level < 0; --level) {
        float px = (a.x + b.x) / 2, py = (a.y + b.y) / 2, t = -1;
        for (int k = 0; k < 3; ++k) {
            const float z = m_walk_map.floor_height(level, px, py);
            t = (z - a.z) / (b.z - a.z);
            px = a.x + (b.x - a.x) * t;
            py = a.y + (b.y - a.y) * t;
        }
        if (t < 0 || t > 1 || px < 0 || py < 0 || px >= static_cast<float>(m_walk_map.width()) || py >= static_cast<float>(m_walk_map.height())) {
            continue;
        }
        const int tx = static_cast<int>(px), ty = static_cast<int>(py);
        if (level == m_walk_map.ground_level() || m_walk_map.walkable(level, tx, ty)) {
            goal_level = level;
            goal = {px, py};
        }
    }
    if (goal_level < 0) return false;
    Walker::Queued next;
    next.walk = true;
    next.level = goal_level;
    next.x = goal[0];
    next.y = goal[1];
    // Go Here joins the Sim's action queue, as anything else it's told to
    // do, with the click a pie menu pick makes.
    if (m_sound_player) m_sound_player("ui_piemenu_primary", 1.0f, 0.0f);
    queue_action(w, std::move(next));
    return true;
}

bool NeighborhoodView::swimming(const Walker& w) const
{
    return m_walk_map.water(w.level, static_cast<int>(std::floor(w.x)), static_cast<int>(std::floor(w.y)));
}

float NeighborhoodView::standing_height(int level, float x, float y) const
{
    // (The spots the ladder and the diving board mark in the water are that
    // far down.)
    constexpr float kInWater = 0.25f;
    const bool water = m_walk_map.water(level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
    return m_walk_map.floor_height(level, x, y) - (water ? kInWater : 0.0f);
}

bool NeighborhoodView::go_by_ladder(Walker& w, Walker::Queued then)
{
    if (m_selected < 0) return false;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    size_t nearest = SIZE_MAX;
    float best = 1e9f;
    for (size_t k = 0; k < pickables.size(); ++k) {
        const Pickable& p = pickables[k];
        if (!is_pool_ladder(p.resource)) continue;
        if (const float d = std::hypot(p.local.m[12] - w.x, p.local.m[13] - w.y); d < best) best = d, nearest = k;
    }
    if (nearest == SIZE_MAX) return false;
    // Its Get In and Get Out are one script, told which.
    constexpr uint16_t kGetInOut = 0x1002;
    const bool in = !swimming(w);
    then.by_ladder = true;
    w.later.push_front(std::move(then));
    log::info("By the pool ladder first: {}", in ? "in" : "out");
    go_to_object(nearest, in ? "Get In" : "Get Out", kGetInOut, static_cast<int>(&w - m_walkers.data()), {static_cast<int16_t>(in ? 1 : 0)});
    return true;
}

void NeighborhoodView::walk_to(Walker& w, int level, float x, float y)
{
    w.pending_tree = 0;
    if (!w.walking()) w.walk_time = 0;
    w.action.clear();
    w.face = false;
    w.path = m_walk_map.find_path(w.level, {w.x, w.y}, level, {x, y});
    w.from = {w.x, w.y, w.z, w.level, false};
    w.next = 0;
    if (w.path.empty()) log::info("No way there from ({:.1f}, {:.1f})", w.x, w.y);
}

void NeighborhoodView::move_walkers(double dt)
{
    constexpr float kTurnRate = 9.0f;    // radians per second
    constexpr float kTurnInPlace = 0.7f; // turns sharper than this stop the Sim first
    const float step = static_cast<float>(std::min(dt, 0.1));
    for (Walker& w : m_walkers) {
        if (!w.walking()) {
            // Arrived: turn to what the Sim came for.
            if (w.face) {
                const float turn = std::remainder(w.face_yaw - w.yaw, 6.28318531f);
                const float max_turn = kTurnRate * step;
                w.yaw += std::clamp(turn, -max_turn, max_turn);
                if (std::abs(turn) <= max_turn) w.face = false;
                place_walker(w);
            }
            if (!w.face && w.pending_tree) start_activity(w);
            if (!w.face && w.social_with) start_social(w);
            continue;
        }
        const auto sim = m_animated_sims.find(w.model);
        if (sim == m_animated_sims.end() || !sim->second.walk) {
            w.path.clear();
            w.next = 0;
            continue;
        }
        const bool in_water = swimming(w);
        {
            const Animation& stride = *gait(sim->second, in_water);
            const double length = std::max(stride.seconds(), 1e-3f);
            const double before = std::fmod(w.walk_time, length);
            w.walk_time += step;
            play_events(stride, before, std::fmod(w.walk_time, length), m_instances[w.instance].world);
        }
        float budget = (in_water ? kSwimSpeed : sim->second.walk_speed) * step;
        while (w.walking()) {
            const LotWalkMap::Waypoint& target = w.path[w.next];
            const float dx = target.x - w.x, dy = target.y - w.y;
            const float dist = std::hypot(dx, dy);
            if (dist < 1e-3f) {
                w.x = target.x, w.y = target.y, w.z = target.z, w.level = target.level;
                w.from = target;
                ++w.next;
                continue;
            }
            // Face along the way (the Sim's front is its +Y), then walk.
            const float heading = std::atan2(-dx, dy);
            float turn = std::remainder(heading - w.yaw, 6.28318531f);
            const float max_turn = kTurnRate * step;
            w.yaw += std::clamp(turn, -max_turn, max_turn);
            turn = std::remainder(heading - w.yaw, 6.28318531f);
            if (std::abs(turn) > kTurnInPlace || budget <= 0) break;
            const float move = std::min(budget, dist);
            w.x += dx / dist * move;
            w.y += dy / dist * move;
            budget -= move;
            if (target.climb) {
                // On stairs the height changes evenly from one end to the other.
                const float total = std::hypot(target.x - w.from.x, target.y - w.from.y);
                const float done = total > 1e-4f ? 1.0f - (dist - move) / total : 1.0f;
                w.z = w.from.z + (target.z - w.from.z) * std::clamp(done, 0.0f, 1.0f);
            } else {
                w.level = target.level;
                w.z = standing_height(w.level, w.x, w.y);
            }
            if (move < dist) break;
        }
        if (!w.walking()) {
            w.path.clear();
            w.next = 0;
        }
        place_walker(w);
    }
}

float NeighborhoodView::first_solid_hit(const gfx::Vec3& a, const gfx::Vec3& b) const
{
    float best = 2;
    if (m_selected < 0) return best;
    auto it = m_lot_solid_triangles.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (it == m_lot_solid_triangles.end()) return best;
    const gfx::Vec3 d = b - a;
    const std::vector<float>& t = it->second;
    for (size_t i = 0; i + 9 <= t.size(); i += 9) {
        // Moller-Trumbore, both sides.
        const gfx::Vec3 p0{t[i], t[i + 1], t[i + 2]}, p1{t[i + 3], t[i + 4], t[i + 5]}, p2{t[i + 6], t[i + 7], t[i + 8]};
        const gfx::Vec3 e1 = p1 - p0, e2 = p2 - p0;
        const gfx::Vec3 h = gfx::cross(d, e2);
        const float det = gfx::dot(e1, h);
        if (std::abs(det) < 1e-9f) continue;
        const float inv = 1.0f / det;
        const gfx::Vec3 s0 = a - p0;
        const float u = gfx::dot(s0, h) * inv;
        if (u < 0 || u > 1) continue;
        const gfx::Vec3 q = gfx::cross(s0, e1);
        const float v = gfx::dot(d, q) * inv;
        if (v < 0 || u + v > 1) continue;
        const float hit = gfx::dot(e2, q) * inv;
        if (hit > 0 && hit < best) best = hit;
    }
    return best;
}

int NeighborhoodView::pick_object(const gfx::Vec3& a, const gfx::Vec3& b) const
{
    if (m_selected < 0) return -1;
    auto list = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (list == m_lot_pickables.end()) return -1;
    int best = -1;
    float best_t = 2;
    // Objects behind a wall or under a floor are out of reach (a little
    // slack for things standing against a wall).
    const float wall = first_solid_hit(a, b) + 0.15f / std::max(1e-3f, std::sqrt(gfx::dot(b - a, b - a)));
    for (size_t k = 0; k < list->second.size(); ++k) {
        const Pickable& p = list->second[k];
        const size_t instance = m_lot_contents_start + p.offset;
        if (instance >= m_instances.size() || !m_instances[instance].visible) continue;
        auto bounds = m_model_bounds.find(m_instances[instance].model);
        const bool flame = p.object_id && p.resource == kFlameModel; // a tile wide, waist high
        if (bounds == m_model_bounds.end() && !flame) continue;
        auto bb = flame ? std::array<float, 6>{-0.5f, -0.5f, 0, 0.5f, 0.5f, 1.2f} : bounds->second;
        // Rugs (broad and flat) aren't picked; small flat things are (an
        // espresso cup is 7 cm tall, a book on the floor or a newspaper
        // less), with a box grown to 15 cm so they can be clicked.
        if (bb[5] - bb[2] < 0.1f && std::max(bb[3] - bb[0], bb[4] - bb[1]) > 0.6f) continue;
        for (int axis = 0; axis < 3; ++axis) {
            constexpr float kSmallest = 0.15f;
            const float size = bb[axis + 3] - bb[axis];
            if (size >= kSmallest) continue;
            const float grow = (kSmallest - size) / 2;
            bb[axis] -= axis == 2 ? 0 : grow;
            bb[axis + 3] += axis == 2 ? 2 * grow : grow;
        }
        // The ray in the object's own space, against its box.
        const gfx::Mat4 to_model = p.local.inverse();
        const gfx::Vec3 ma = to_model.project(a), mb = to_model.project(b);
        const float d[3] = {mb.x - ma.x, mb.y - ma.y, mb.z - ma.z}, o[3] = {ma.x, ma.y, ma.z};
        float t0 = 0, t1 = 1;
        for (int axis = 0; axis < 3 && t0 <= t1; ++axis) {
            if (std::abs(d[axis]) < 1e-9f) {
                if (o[axis] < bb[axis] || o[axis] > bb[axis + 3]) t0 = 2;
                continue;
            }
            float ta = (bb[axis] - o[axis]) / d[axis], tb = (bb[axis + 3] - o[axis]) / d[axis];
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
        }
        if (t0 <= t1 && t0 < best_t && t0 < wall) {
            best = static_cast<int>(k);
            best_t = t0;
        }
    }
    return best;
}

bool NeighborhoodView::run_at_once(Walker& w, size_t object, const std::string& action, uint16_t tree, const std::vector<int16_t>& args)
{
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    if (!tree || object >= pickables.size()) return false;
    const Pickable& p = pickables[object];
    auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    auto owner = m_vm_objects.find(static_cast<int16_t>(p.object_id));
    if (me == m_vm_objects.end() || owner == m_vm_objects.end() || !owner->second.guid) return false;
    std::optional<MenuEntry> entry;
    for (const MenuEntry& e : menu_of(p, 0)) {
        if (e.immediate && e.action == tree && (!entry || e.name == action)) entry = e;
    }
    if (!entry) return false;
    set_script_globals();
    lab_interaction_started(w, p, action);
    // Which interaction it is, on what (see start_activity), as long as it
    // runs: the Sim may be in the middle of another.
    constexpr size_t kCurrentInteraction = 21, kCurrentObject = 80;
    auto& data = me->second.person_data;
    const auto before = data;
    if (data.size() > kCurrentObject) {
        data[kCurrentInteraction] = static_cast<int16_t>(entry->name_index);
        data[kCurrentObject] = owner->first;
    }
    const VmObject owner_copy = owner->second; // the map may grow while it runs
    m_vm.run_immediately(tree, me->first, owner_copy, args, [&](const SimAntics::PlanStep& st) {
        if (st.object_animation.empty()) return;
        update_script_graphics();
        if (const Pickable* on = pickable_of(st.object)) play_object_animation(on->offset, on->resource, st.object_animation, false, st.mirrored, st.backwards);
    });
    me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    if (me != m_vm_objects.end() && before.size() > kCurrentObject && me->second.person_data.size() > kCurrentObject) {
        me->second.person_data[kCurrentInteraction] = before[kCurrentInteraction];
        me->second.person_data[kCurrentObject] = before[kCurrentObject];
    }
    log::info("{} on {}: run at once", action, p.resource);
    update_script_graphics();
    return true;
}

void NeighborhoodView::go_to_object(size_t object, const std::string& action, uint16_t tree, int walker, std::vector<int16_t> args)
{
    if (walker < 0) walker = m_selected_sim;
    if (walker < 0 || static_cast<size_t>(walker) >= m_walkers.size() || m_selected < 0) return;
    Walker& w = m_walkers[static_cast<size_t>(walker)];
    if (run_at_once(w, object, action, tree, args)) return;
    if (w.activity) {
        Walker::Queued next;
        next.object = object;
        next.action = action;
        next.tree = tree;
        next.args = args;
        if (interrupt_activity(w, next)) return;
        end_activity(w);
    }
    w.pending_tree = 0;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    if (object >= pickables.size()) return;
    const Pickable& p = pickables[object];
    // Something the Sim holds: no walking. A vehicle a script brought: its
    // own script walks the Sim to the nearest door (walked up to as other
    // things are, the Sim went through the car to its front, and then got
    // in on the street side).
    const int16_t id = static_cast<int16_t>(p.object_id);
    // (In its hand, or on what's in its hand: food on a tray.)
    bool in_hand = false;
    for (int16_t at = id, up = 0; at && up < 8 && !in_hand; ++up) {
        const auto o = m_vm_objects.find(at);
        at = o == m_vm_objects.end() ? int16_t{0} : o->second.container;
        in_hand = at == static_cast<int16_t>(w.object_id);
    }
    const auto held = m_script_held.find(id);
    in_hand = in_hand || (held != m_script_held.end() && held->second == static_cast<int16_t>(w.object_id));
    const bool vehicle = m_script_objects.count(id) && std::any_of(m_virtual_parts.begin(), m_virtual_parts.end(), [&](const auto& part) { return part.second == id; });
    // A flame's scripts walk the Sim themselves: to where it can be put out
    // from, or not at all (panicking, the Sim walked into the fire).
    const bool flame = p.resource == kFlameModel;
    // From the water its script swims it to the ladder.
    if (vehicle || flame || in_hand || swimming(w)) {
        w.path.clear();
        w.next = 0;
        w.face = false;
        w.action = action;
        w.pending_tree = tree;
        w.pending_args = std::move(args);
        w.pending_object = object;
        start_activity(w);
        return;
    }
    const float ox = p.local.m[12], oy = p.local.m[13], oz = p.local.m[14];
    const int level = m_walk_map.level_at(ox, oy, oz);
    // The object's front is its own +Y; stand in front of it if there's
    // room, else on the nearest open side. Big objects are walked to from
    // their box's edge.
    float reach = 0.5f;
    if (auto bounds = m_model_bounds.find(m_instances[m_lot_contents_start + p.offset].model); bounds != m_model_bounds.end()) {
        const auto& bb = bounds->second;
        reach = std::clamp(std::max({-bb[0], bb[3], -bb[1], bb[4]}), 0.5f, 3.0f);
    }
    const float yaw = std::atan2(p.local.m[1], p.local.m[0]);
    std::vector<LotWalkMap::Waypoint> best;
    float best_length = 1e9f;
    bool front = false;
    for (int k = 0; k < 8 && !front; ++k) {
        // Front first, then the sides, then behind.
        static constexpr int kOrder[8] = {0, 1, 7, 2, 6, 3, 5, 4};
        const float angle = yaw + static_cast<float>(kOrder[k]) * 0.785398f;
        for (float dist : {reach + 0.5f, 1.0f, reach + 1.0f}) {
            const float gx = ox - std::sin(angle) * dist, gy = oy + std::cos(angle) * dist;
            if (gx < 0 || gy < 0 || gx >= static_cast<float>(m_walk_map.width()) || gy >= static_cast<float>(m_walk_map.height())) continue;
            if (!m_walk_map.walkable(level, static_cast<int>(gx), static_cast<int>(gy))) continue;
            auto path = m_walk_map.find_path(w.level, {w.x, w.y}, level, {gx, gy});
            const bool here = std::hypot(gx - w.x, gy - w.y) < 0.3f && w.level == level;
            if (path.empty() && !here) continue;
            float length = 0;
            float px = w.x, py = w.y;
            for (const auto& wp : path) {
                length += std::hypot(wp.x - px, wp.y - py);
                px = wp.x;
                py = wp.y;
            }
            if (length < best_length) {
                best = std::move(path);
                best_length = length;
                front = kOrder[k] == 0;
            }
            break;
        }
        if (!best.empty() && k >= 2) break; // a side will do; don't go round the back
    }
    if (best.empty() && best_length > 1e8f) {
        log::info("No way to {} from ({:.1f}, {:.1f})", action, w.x, w.y);
        return;
    }
    if (!w.walking()) w.walk_time = 0;
    w.path = std::move(best);
    w.from = {w.x, w.y, w.z, w.level, false};
    w.next = 0;
    w.action = action;
    w.pending_tree = tree;
    w.pending_args = std::move(args);
    w.pending_object = object;
    // Once there, face the object.
    const LotWalkMap::Waypoint end = w.path.empty() ? w.from : w.path.back();
    w.face = true;
    w.face_yaw = std::atan2(-(ox - end.x), oy - end.y);
}

bool NeighborhoodView::pie_event(const SDL_Event& ev)
{
    // The application's PieMenuView takes the mouse while the menu is open;
    // nothing reaches the lot behind it.
    if (!m_pie) return false;
    switch (ev.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        return true;
    default:
        return false;
    }
}

void NeighborhoodView::choose_pie_item(int item)
{
    if (!m_pie) return;
    if (item >= 0 && static_cast<size_t>(item) < m_pie->items.size()) {
        const size_t k = static_cast<size_t>(item);
        // The picked Sim adds it to its action queue.
        if (m_selected_sim >= 0 && static_cast<size_t>(m_selected_sim) < m_walkers.size()) {
            Walker::Queued q;
            q.object = m_pie->object;
            q.sim = m_pie->sim;
            q.action = m_pie->items[k];
            q.tree = k < m_pie->actions.size() ? m_pie->actions[k] : 0;
            if (k < m_pie->args.size()) q.args = m_pie->args[k];
            queue_action(m_walkers[static_cast<size_t>(m_selected_sim)], std::move(q));
        }
    }
    m_pie.reset();
    m_rotating = false;
    m_panning = false;
}

// ------------------------------------------------------------ interactions

std::string NeighborhoodView::text_entry(uint32_t group, uint16_t table, uint16_t index)
{
    const uint64_t key = static_cast<uint64_t>(group) << 16 | table;
    auto it = m_text_lists.find(key);
    if (it == m_text_lists.end()) {
        std::optional<StringTable> list;
        std::string error;
        if (auto d = m_resources.read({type_ids::TextList, group, table, 0}, error)) list = StringTable::parse(*d, error);
        it = m_text_lists.emplace(key, std::move(list)).first;
    }
    if (!it->second) return {};
    return it->second->get(index).value_or(std::string{});
}

std::vector<std::string> NeighborhoodView::text_list(uint32_t group, uint16_t table)
{
    // Lists can have empty entries in the middle: read to the table's end.
    text_entry(group, table, 0);
    std::vector<std::string> out;
    const auto it = m_text_lists.find(static_cast<uint64_t>(group) << 16 | table);
    if (it == m_text_lists.end() || !it->second) return out;
    for (uint16_t i = 0; i < 4096; ++i) {
        auto entry = it->second->get(i);
        if (!entry) break;
        out.push_back(std::move(*entry));
    }
    return out;
}

void NeighborhoodView::start_activity(Walker& w)
{
    const uint16_t tree = w.pending_tree;
    w.pending_tree = 0;
    if (m_selected < 0) return;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    const int16_t hidden = w.pending_hidden;
    w.pending_hidden = 0;
    // An object not on show stands in as one with no model.
    Pickable unseen;
    if (w.pending_object >= pickables.size()) {
        const auto o = m_vm_objects.find(hidden);
        if (!hidden || o == m_vm_objects.end()) return;
        unseen.object_id = static_cast<uint16_t>(hidden);
        const ObjectDefinition* def = m_definitions.find(o->second.guid);
        unseen.resource = def ? def->name : std::format("object {}", hidden);
    }
    const bool shown = w.pending_object < pickables.size();
    const Pickable& p = shown ? pickables[w.pending_object] : unseen;
    auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    auto owner = m_vm_objects.find(static_cast<int16_t>(p.object_id));
    if (me == m_vm_objects.end() || owner == m_vm_objects.end() || !owner->second.guid) {
        log::info("{}: no script state for {}", w.action, p.resource);
        return;
    }
    set_script_globals();
    Activity a;
    a.object = shown ? w.pending_object : SIZE_MAX;
    a.instance = shown ? m_lot_contents_start + p.offset : 0;
    a.name = w.action;
    a.tree = tree;
    if (shown) lab_interaction_started(w, p, w.action);
    if (w.motives_known) {
        me->second.motives = w.motives;
        me->second.motives_known = true;
    }
    // Live: the game's own action script, run until it waits. What it
    // changes (the object's state, the Sim's needs) is kept.
    const VmObject owner_copy = owner->second; // the map may grow while it runs
    // The interaction's priority, kept in the Sim's person data while it
    // runs: scripts that loop (sleeping) stop once it is 0. What the player
    // asks for runs at the top one.
    constexpr size_t kPriority = 0x21;
    if (me->second.person_data.size() > kPriority) me->second.person_data[kPriority] = 100;
    // Which of the object's interactions it is ("ci: Current Interaction
    // Index", person data 21): scripts several entries share tell them
    // apart by it (a bookcase's Study.../Cooking, Mechanical and Cleaning).
    constexpr size_t kCurrentInteraction = 21;
    if (shown && me->second.person_data.size() > kCurrentInteraction) {
        const auto entries = menu_of(p, 0);
        const MenuEntry* entry = nullptr;
        for (const MenuEntry& e : entries) {
            if (e.action == tree && e.name == w.action) entry = &e;
        }
        for (const MenuEntry& e : entries) {
            if (!entry && e.action == tree) entry = &e;
        }
        if (entry) me->second.person_data[kCurrentInteraction] = static_cast<int16_t>(entry->name_index);
    }
    // And the object it's on ("ci: Current Interaction Object ID", 80):
    // juggling picks what to juggle by it (cups at an espresso machine,
    // balls when it's 0).
    constexpr size_t kCurrentObject = 80;
    if (me->second.person_data.size() > kCurrentObject) me->second.person_data[kCurrentObject] = owner_copy.id;
    const std::vector<int16_t> args = std::move(w.pending_args);
    w.pending_args.clear();
    m_starting_hidden = shown ? 0 : me->first;
    SimAntics::Thread thread = m_vm.start(tree, me->second, owner_copy, owner_copy.id, args);
    m_starting_hidden = 0;
    // (A few hand-overs in a row at most: scripts that hand back and forth stop.)
    static int handing_over = 0;
    if (thread.done && thread.animations == 0 && thread.error.empty() && w.queued && handing_over < 4) {
        // Done at once by handing over to what it queued (eating a serving:
        // take a plate from its platter first): that goes next.
        log::info("{} on {}: the script handed over to {}", a.name, p.resource, w.queued->action);
        const Walker::Queued next = std::move(*w.queued);
        w.queued.reset();
        ++handing_over;
        start_queued(w, next);
        --handing_over;
        return;
    }
    if (thread.done && thread.animations == 0 && thread.error.empty() && thread.assumed == 0) {
        // Run to its end with nothing taken on trust: the game's own script
        // found nothing to do (a bed already made, no toddler to bathe), so
        // the interaction is over, as in the game.
        log::info("{} on {}: the script ended at once with nothing to do", a.name, p.resource);
        sweep_activity_ended(w, a, "ended", 0, 0, {});
        if (w.activity) {
            w.activity.reset();
            place_walker(w);
        }
        return;
    }
    if (thread.done && thread.animations == 0) {
        log::info("{} on {}: the script ended at once ({}){}", a.name, p.resource, thread.error.empty() ? "nothing to play" : thread.error,
            shown ? "; working it out ahead instead" : "");
        if (shown) start_planned_activity(w, p, tree, std::move(a));
        return;
    }
    log::info("{} on {}: running its script live", a.name, p.resource);
    a.thread = std::move(thread);
    w.activity = std::move(a);
    follow_script(w);
}

bool NeighborhoodView::start_planned_activity(Walker& w, const Pickable& p, uint16_t tree, Activity a)
{
    auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    auto owner = m_vm_objects.find(static_cast<int16_t>(p.object_id));
    if (me == m_vm_objects.end() || owner == m_vm_objects.end()) return false;
    // Worked out on copies: nothing the plan changes is kept.
    VmObject sim = me->second;
    // Restoring the map below frees its nodes, so keep the object by value.
    const VmObject object = owner->second;
    std::unordered_map<int16_t, VmObject> saved = m_vm_objects;
    a.thread.reset();
    a.plan = m_vm.plan(tree, sim, object, object.id,
        [this](uint32_t group, uint16_t table, uint16_t index) { return text_entry(group, table, index); });
    m_vm_objects = std::move(saved);
    // When working the script out ahead went wrong (no animation for the
    // object, or only a refusal), fall back on the object's own animation
    // list: the interaction's get-in or start, then its loop.
    const bool uses_object = std::any_of(a.plan.steps.begin(), a.plan.steps.end(), [](const SimAntics::PlanStep& st) {
        return st.sim_animation.size() > 4 && st.sim_animation[1] == '2' && st.sim_animation[2] == 'o';
    });
    if (!uses_object) {
        if (auto fallback = animation_list_plan(object, p.resource, a.name); !fallback.steps.empty()) {
            log::info("{} on {}: the script's own plan had no use of the object; using its animation list", a.name, p.resource);
            a.plan = std::move(fallback);
        }
    }
    size_t sim_steps = 0;
    for (const auto& st : a.plan.steps) sim_steps += st.sim_animation.empty() ? 0 : 1;
    log::info("{} on {}: {} animation steps ({} for the Sim){}, {} instructions taken to succeed", a.name, p.resource,
        a.plan.steps.size(), sim_steps, a.plan.complete ? "" : std::format(", cut off ({})", a.plan.stopped), a.plan.assumed);
    sweep_activity_ended(w, a, a.plan.complete ? std::string("worked out ahead") : std::format("worked out ahead, cut off ({})", a.plan.stopped),
        static_cast<int>(sim_steps), static_cast<int>(a.plan.assumed), {});
    if (a.plan.steps.empty()) {
        if (w.activity) {
            w.activity.reset();
            place_walker(w);
        }
        return false;
    }
    match_get_in(w, a.plan, static_cast<int16_t>(p.object_id));
    a.step = 0;
    a.time = 0;
    a.animation = nullptr;
    w.activity = std::move(a);
    begin_step(w);
    return true;
}

namespace {
// A get-in's way back, as the objects' animation tables pair them: "getIn"
// becomes "getOut", and a get-in that leaves the chair out from the table
// ("leaveOut") is undone by the get-out from there ("fromOut"):
// a2o-chairDining-getIn-rightHand-leaveOut-SE ->
// a2o-chairDining-getOut-rightHand-fromOut-SE. False if it isn't a get-in.
bool get_out_name(std::string& name)
{
    const std::string lower = lowercase(name);
    const size_t at = lower.find("getin");
    if (at == std::string::npos) return false;
    name.replace(at, 5, name[at + 3] == 'I' ? "getOut" : "getout");
    if (const size_t out = lowercase(name).find("leaveout"); out != std::string::npos) {
        name.replace(out, 8, name[out + 5] == 'O' ? "fromOut" : "fromout");
    }
    return true;
}
} // namespace

bool NeighborhoodView::interrupt_activity(Walker& w, Walker::Queued next)
{
    if (!w.activity || !w.activity->thread) return false;
    Activity& a = *w.activity;
    if (a.thread->done) {
        // Left seated by its script: get up first, the get-in's way back
        // ("...-getin..." to "...-getout..."), Sim and object together.
        if (a.getting_out) {
            w.queued = std::move(next);
            return true;
        }
        if (!a.holding) return false;
        w.queued = std::move(next);
        if (get_up(w)) return true;
        w.queued.reset();
        return false;
    }
    if (!a.thread->interrupted) log::info("{}: asked to stop", a.name);
    a.thread->interrupted = true;
    w.queued = std::move(next);
    return true;
}

std::optional<SimAntics::PlanStep> NeighborhoodView::sat_down(const Walker& w)
{
    if (!w.activity || w.activity->plan.steps.empty()) return std::nullopt;
    if (lowercase(w.activity->plan.steps.back().sim_animation).find("getout") != std::string::npos) return std::nullopt;
    const auto seat = m_vm_objects.find(w.seated_in);
    if (seat == m_vm_objects.end()) return std::nullopt;
    for (const uint32_t group : {seat->second.private_group, seat->second.semi_group}) {
        if (!group) continue;
        for (const std::string& name : text_list(group, 0x81)) {
            if (!lowercase(name).ends_with("-getin-n")) continue; // from the front
            SimAntics::PlanStep in;
            in.sim_animation = name;
            in.object = w.seated_in;
            return in;
        }
    }
    return std::nullopt;
}

bool NeighborhoodView::get_up(Walker& w)
{
    Activity& a = *w.activity;
    if (a.plan.steps.empty()) return false;
    // The get-in that seated it, undone (its last step when that was it).
    SimAntics::PlanStep out = a.seated ? *a.seated : a.plan.steps.back();
    auto swap = get_out_name;
    if (!swap(out.sim_animation)) return false;
    if (!out.object_animation.empty() && !swap(out.object_animation)) out.object_animation.clear();
    const bool placed = a.placed;
    a.placed = true; // stay where the get-in put the Sim
    if (!play_script_animation(w, out)) {
        a.placed = placed;
        return false;
    }
    log::info("{}: getting up ({})", a.name, out.sim_animation);
    a.getting_out = true;
    a.animation_wait = false;
    return true;
}

const NeighborhoodView::Pickable* NeighborhoodView::pickable_of(int16_t object_id) const
{
    if (m_selected < 0) return nullptr;
    auto it = m_lot_pickables.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (it == m_lot_pickables.end()) return nullptr;
    for (const Pickable& p : it->second) {
        if (static_cast<int16_t>(p.object_id) == object_id) return &p;
    }
    return nullptr;
}

std::optional<NeighborhoodView::DrawnPart> NeighborhoodView::drawn_part(int16_t id, int32_t lot)
{
    const auto pickables = m_lot_pickables.find(lot);
    if (pickables == m_lot_pickables.end()) return std::nullopt;
    auto drawn = [&](int16_t object_id) -> const Pickable* {
        for (const Pickable& p : pickables->second) {
            if (static_cast<int16_t>(p.object_id) == object_id) return &p;
        }
        return nullptr;
    };
    if (auto part = m_virtual_parts.find(id); part != m_virtual_parts.end()) {
        // One of a bought object's: its own tile, from its lead's along the
        // model's axes.
        const auto o = m_vm_objects.find(id);
        const Pickable* whole = is_bought(part->second, lot) ? drawn(part->second) : nullptr;
        if (whole && o != m_vm_objects.end()) {
            const auto lead = m_vm_objects.find(part->second);
            const uint16_t at = o->second.definition[objd_field::PartNumber];
            const uint16_t from = lead == m_vm_objects.end() || lead->second.definition[objd_field::PartNumber] == 0xFFFF ? 0
                                                                                                      : lead->second.definition[objd_field::PartNumber];
            return DrawnPart{whole, (at >> 8) - (from >> 8), (at & 0xFF) - (from & 0xFF)};
        }
        id = part->second; // by the part that was saved
    }
    if (const Pickable* p = drawn(id)) return DrawnPart{p, 0, 0};
    // Moved by the difference in the parts' sections along the drawn
    // part's own axes (the section's high byte along its x, the low byte
    // along its y).
    const auto o = m_vm_objects.find(id);
    const auto known = m_drawn_parts.find(id);
    constexpr size_t kMasterId = 10, kSection = 11;
    if (o == m_vm_objects.end() || o->second.person || !o->second.private_group || o->second.definition[kMasterId] == 0) return std::nullopt;
    for (const auto& [other, q] : m_vm_objects) {
        if (other == id || q.private_group != o->second.private_group || q.definition[kMasterId] != o->second.definition[kMasterId] ||
            (known != m_drawn_parts.end() ? other != known->second
                                          : std::abs(other - id) > part_span(o->second.private_group, o->second.definition[kMasterId]))) {
            continue;
        }
        if (const Pickable* p = drawn(other)) {
            return DrawnPart{p, (o->second.definition[kSection] >> 8) - (q.definition[kSection] >> 8),
                (o->second.definition[kSection] & 0xFF) - (q.definition[kSection] & 0xFF)};
        }
    }
    return std::nullopt;
}

namespace {
constexpr int kOffLot = 1 << 20; // a content level no floor reaches: not shown
} // namespace

std::string NeighborhoodView::script_object_model(const VmObject& o)
{
    if (!o.private_group) return {};
    // The game's own helpers (controllers, trackers, markers, reactions)
    // aren't seen, even where their model list names something.
    if (const ObjectDefinition* def = m_definitions.find(o.guid)) {
        const std::string kind = lowercase(def->name);
        for (const char* helper : {"_", "congregator", "controller", "tracker", "reaction", "social", "emitter", "fade", "idle",
                                   "behavior", "memory", "skill", "repair", "overhead", "reservetile", "placeholder", "disease",
                                   "burglar - npc", "toddler interaction", "weather", "accessory - window marker"}) {
            if (kind.starts_with(helper)) return {};
        }
    }
    std::string error;
    auto data = m_resources.read({0x53545223, o.private_group, 0x85, 0}, error);
    if (!data) return {};
    auto list = StringTable::parse(*data, error);
    if (!list) return {};
    const auto hidden_model = [](const std::string& name) {
        if (name == "-") return true;  // a list's placeholder entry
        const std::string lower = lowercase(name);
        for (const char* mark : {"null", "placeholder", "marker", "reservetile", "groupconversation", "footprint", "debug", "dummy"}) {
            if (lower.find(mark) != std::string::npos) return true;
        }
        return false;
    };
    // The one its graphic (object data 0) picks, once a script has set it:
    // one chess piece object is any of the six pieces, or the box of them,
    // by its graphic.
    if (!o.data.empty() && o.data[0] > 0 && static_cast<size_t>(o.data[0]) < list->count(1)) {
        const std::string name = list->get(static_cast<size_t>(o.data[0]), 1).value_or("");
        if (!name.empty() && !hidden_model(name) && model_id(name + "_cres") >= 0) return name;
    }
    // Food lists a null model first and its real looks after it, so food
    // takes the first entry that is a real model.
    bool food = false;
    if (const ObjectDefinition* def = m_definitions.find(o.guid)) food = lowercase(def->name).starts_with("food");
    for (size_t i = 0; i < list->count(1); ++i) {
        const std::string name = list->get(i, 1).value_or("");
        if (name.empty()) continue;
        // Helpers that mark spots for the game's own use aren't drawn.
        if (!hidden_model(name) && model_id(name + "_cres") >= 0) return name;
        if (!food) return {};
    }
    return {};
}

void NeighborhoodView::update_script_graphics()
{
    if (m_script_lot == 0 || m_selected < 0 || m_lots[static_cast<size_t>(m_selected)].id != m_script_lot) return;
    auto& pickables = m_lot_pickables[m_script_lot];
    auto& contents = m_lot_contents[m_script_lot];
    // What scripts made, and the lot's own objects scripts run (a dollhouse
    // stomped flat shows its broken look). The lot's own keep the look they
    // were placed with until a script changes their graphic.
    std::vector<std::pair<int16_t, size_t>> shown(m_script_pickables.begin(), m_script_pickables.end());
    for (size_t k = 0; k < pickables.size(); ++k) {
        const auto id = static_cast<int16_t>(pickables[k].object_id);
        if (id > 0 && !m_script_pickables.contains(id)) shown.emplace_back(id, k);
    }
    for (const auto& [id, k] : shown) {
        const auto o = m_vm_objects.find(id);
        if (o == m_vm_objects.end() || k >= pickables.size()) continue;
        const int16_t graphic = o->second.data.empty() ? int16_t{0} : o->second.data[0];
        const auto seen = m_script_graphic.find(id);
        if (seen != m_script_graphic.end() && seen->second == graphic) continue;
        const bool first_look = seen == m_script_graphic.end();
        m_script_graphic[id] = graphic;
        if (first_look && !m_script_pickables.contains(id)) continue;
        Pickable& p = pickables[k];
        const std::string model = script_object_model(o->second);
        if (model.empty() || model == p.resource) continue;
        const int model_index = model_id(model + "_cres");
        if (model_index < 0) continue;
        log::debug("{} now looks like {} (graphic {}), not {}", id, model, graphic, p.resource);
        // The old look's moving copy goes; the new one is posed afresh.
        const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_script_lot)) << 32 | p.offset;
        m_animated_objects.erase(key);
        m_script_held_posed.erase(id);
        p.resource = model;
        if (p.offset < contents.size()) contents[p.offset].model = model_index;
        if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) m_instances[instance].model = model_index;
        apply_script_material(id);
        if (auto pose = m_script_held_pose.find(id); pose != m_script_held_pose.end()) {
            if (play_object_animation(p.offset, p.resource, pose->second.first, false, pose->second.second)) m_script_held_posed.insert(id);
        }
    }
}

void NeighborhoodView::hide_script_object(int16_t id)
{
    auto it = m_script_pickables.find(id);
    if (it == m_script_pickables.end()) return;
    auto& pickables = m_lot_pickables[m_script_lot];
    auto& levels = m_lot_levels[m_script_lot];
    if (it->second < pickables.size()) {
        const size_t offset = pickables[it->second].offset;
        if (offset < levels.content_level.size()) levels.content_level[offset] = kOffLot;
    }
    if (m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].id == m_script_lot) show_lot_view();
}

void NeighborhoodView::hide_with_contents(int16_t id, int depth)
{
    hide_script_object(id);
    const auto o = m_vm_objects.find(id);
    if (o == m_vm_objects.end() || depth > 4) return;
    for (const int16_t child : o->second.slot_contents) {
        if (child && m_script_pickables.contains(child)) hide_with_contents(child, depth + 1);
    }
}

void NeighborhoodView::forget_script_objects()
{
    for (const auto& [id, pickable] : m_script_pickables) {
        auto& pickables = m_lot_pickables[m_script_lot];
        if (auto adopted = m_adopted.find(id); adopted != m_adopted.end()) {
            // The lot's own: back where the lot has it.
            if (pickable >= pickables.size() || pickables[pickable].object_id != static_cast<uint16_t>(id)) continue;
            Pickable& p = pickables[pickable];
            p.local = adopted->second.local;
            p.as_saved = true;
            auto& contents = m_lot_contents[m_script_lot];
            if (p.offset < contents.size()) contents[p.offset].world = m_lot_world * p.local * p.saved_pose;
            if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size() && m_selected >= 0 &&
                m_script_lot == m_lots[static_cast<size_t>(m_selected)].id) {
                m_instances[instance].world = m_lot_world * p.local * p.saved_pose;
            }
            auto& levels = m_lot_levels[m_script_lot];
            if (p.offset < levels.content_level.size()) levels.content_level[p.offset] = adopted->second.level;
            reset_object_pose(p.offset);
            continue;
        }
        hide_script_object(id);
        if (pickable < pickables.size()) pickables[pickable].object_id = 0;
    }
    m_adopted.clear();
    m_script_pickables.clear();
    m_script_held.clear();
    m_script_lights.clear();
    m_script_held_bone.clear();
    m_script_held_posed.clear();
    m_script_held_pose.clear();
    m_script_graphic.clear();
    m_script_material.clear();
    // What scripts changed the looks of, as the lot has it.
    for (const auto& [key, model] : m_looks_before) {
        const auto contents = m_lot_contents.find(static_cast<int32_t>(key >> 32));
        const size_t offset = key & 0xFFFFFFFF;
        if (contents == m_lot_contents.end() || offset >= contents->second.size()) continue;
        contents->second[offset].model = model;
        const size_t instance = m_lot_contents_start + offset;
        if (m_selected >= 0 && contents->first == m_lots[static_cast<size_t>(m_selected)].id && instance < m_instances.size()) m_instances[instance].model = model;
    }
    m_looks_before.clear();
    // Their sounds stop with them.
    stop_script_sounds();
}

void NeighborhoodView::apply_script_material(int16_t id)
{
    const auto worn = m_script_material.find(id);
    const auto shown = m_script_pickables.find(id);
    if (worn == m_script_material.end() || shown == m_script_pickables.end() || m_script_lot == 0) return;
    const auto& pickables = m_lot_pickables[m_script_lot];
    if (shown->second >= pickables.size()) return;
    for (const auto& [part, material] : worn->second) wear_material(m_script_lot, pickables[shown->second], part, material);
}

void NeighborhoodView::wear_material(int32_t lot, const Pickable& p, const std::string& part, const std::string& material)
{
    auto& contents = m_lot_contents[lot];
    const auto m = m_models.shared_material(material);
    if (p.offset >= contents.size() || !m) return;
    // Made as the one it shows is, but for this.
    VariantRecipe recipe;
    if (const auto was = m_variant_recipes.find(contents[p.offset].model); was != m_variant_recipes.end()) {
        recipe = was->second;
    } else {
        std::string error;
        const auto model = m_models.load(p.resource + "_cres", error);
        if (!model) return;
        const auto walls = std::count_if(model->meshes.begin(), model->meshes.end(), [](const ModelMesh& mesh) { return is_wall_shadow(mesh.part); });
        recipe.keep.assign(static_cast<size_t>(walls), true);
    }
    if (part.empty()) recipe.materials.clear();
    recipe.materials[part] = material;
    const int model = model_variant(p.resource + "_cres", recipe.keep, recipe.cutout, recipe.materials);
    if (model < 0) return;
    contents[p.offset].model = model;

    const size_t instance = m_lot_contents_start + p.offset;
    const bool showing = m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].id == lot && instance < m_instances.size();
    const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(lot)) << 32 | p.offset;
    if (auto a = m_animated_objects.find(key); a != m_animated_objects.end() && a->second.model >= 0) {
        // Posed by an animation (a piece held in the hand): its own copy,
        // recoloured.
        use_material(a->second.rest, part, *m);
        if (!use_material(a->second.posed, part, *m)) return;
        m_model_renderer.remove(a->second.model);
        a->second.model = m_model_renderer.add(a->second.posed);
        note_bounds(a->second.model, a->second.posed);
        note_glows(a->second.model, a->second.posed);
        if (showing) m_instances[instance].model = a->second.model;
        return;
    }
    if (showing) m_instances[instance].model = model;
}

bool NeighborhoodView::place_script_object(int16_t id, SimAntics::Put how, int16_t ref, int slot)
{
    using Put = SimAntics::Put;
    if (m_selected < 0) return false;
    const bool was_held = m_script_held.erase(id) > 0;
    m_script_held_bone.erase(id);
    // Out of the hand: as it stands, not as the hand held it.
    m_script_held_pose.erase(id);
    overlay_script_object(id, "");
    const bool held_posed = m_script_held_posed.erase(id) > 0;
    if (auto it = m_script_pickables.find(id); (held_posed || (was_held && how != Put::Held)) && it != m_script_pickables.end()) {
        const auto& pickables = m_lot_pickables[m_script_lot];
        if (it->second < pickables.size()) {
            const size_t offset = pickables[it->second].offset;
            // Also a carrying pose its script played on it (a dessert
            // plate's, raised and tipped for the hand: left on, the plate
            // covered the pastry on it once it was on the table).
            const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | offset;
            const auto moving = m_animated_objects.find(key);
            const bool carried = moving != m_animated_objects.end() && moving->second.animation && moving->second.name.ends_with("-carry");
            if (held_posed || carried) reset_object_pose(offset, true);
        }
    }
    m_script_places.erase(id);
    if (how == Put::Away) {
        hide_with_contents(id);
        return true;
    }
    // Into a rig a Sim holds (juggling's cups into the juggling rig): shown
    // at the Sim, then moved with the rig (place_rig_contents).
    if (how == Put::OnSlot) {
        const auto rig = m_vm_objects.find(ref);
        const auto held = m_script_held.find(ref);
        if (rig != m_vm_objects.end() && held != m_script_held.end() && !pickable_of(ref) && rig_skeleton(rig->second)) {
            return place_script_object(id, Put::At, held->second);
        }
    }
    if (how == Put::Held) {
        // Shown where its holder is, then kept at the holder's hand as it moves.
        if (!place_script_object(id, Put::At, ref)) hide_with_contents(id);
        m_script_held[id] = ref;
        std::string bone = m_event_bone;
        // The hand an animation's event names is the animation's own: played
        // mirrored, that's the Sim's other hand. Which hand holds it is
        // settled then, and it stays in that hand whatever plays next (a
        // dining chair's get-in played mirrored, with the hand that holds the
        // cup left out, kept the cup; the hand was swapped with every
        // mirrored animation instead, so the cup jumped to the other hand
        // and the scripts, which know it in the first, never put it down).
        bool mirrored = false;
        if (!bone.empty()) {
            for (const Walker& w : m_walkers) {
                if (static_cast<int16_t>(w.object_id) == ref) mirrored = w.activity && w.activity->animation && w.activity->plays_mirrored();
            }
            if (mirrored) bone = mirrored_bone(bone);
            // In its second hand (slot 1), with the first full: the other
            // hand than the event's (a captured chess piece, taken as the
            // moving piece is held).
            if (slot == 1 && bone.starts_with("r_")) bone = mirrored_bone(bone);
        }
        if (bone.empty()) bone = slot == 1 ? "l_hand_grip" : "r_hand_grip";
        m_script_held_bone[id] = bone;
        // Held as the event says ("snapObjectPose": an espresso cup turned
        // upright in the hand, not on its side as its model lies).
        if (!m_event_pose.empty()) {
            if (auto it = m_script_pickables.find(id); it != m_script_pickables.end()) {
                const auto& pickables = m_lot_pickables[m_script_lot];
                if (it->second < pickables.size()) {
                    const Pickable& p = pickables[it->second];
                    // (Mirrored with the hand: the other hand's grip is the
                    // first one's mirror image, and a cup upright in one hand
                    // would otherwise be upside down in the other.)
                    if (play_object_animation(p.offset, p.resource, m_event_pose, false, mirrored)) m_script_held_posed.insert(id);
                    m_script_held_pose[id] = {m_event_pose, mirrored};
                }
            }
        }
        return true;
    }
    // Where the object it goes by is, and which way that faces (its front is its +Y).
    float rx = 0, ry = 0, rz = 0, ryaw = 0;
    int level = 0;
    const Pickable* by = nullptr;
    bool found = false;
    for (const Walker& w : m_walkers) {
        if (static_cast<int16_t>(w.object_id) != ref) continue;
        rx = w.x, ry = w.y, rz = w.z, ryaw = w.yaw, level = w.level;
        found = true;
    }
    if (!found) {
        if (auto held = m_script_held.find(ref); held != m_script_held.end()) ref = held->second;
        if ((by = pickable_of(ref))) {
            rx = by->local.m[12], ry = by->local.m[13], rz = by->local.m[14];
            ryaw = std::atan2(by->local.m[1], by->local.m[0]);
            level = m_walk_map.level_at(rx, ry, rz);
            found = true;
        }
    }
    if (!found && m_vm.where) {
        // By something not drawn whose place scripts know (a flame: fire
        // is an unseen marker with effects on it; the far end of a table):
        // there, facing as the lot does. A fire spreading from a flame was
        // put nowhere, so it never knew a tile already burned and kept
        // lighting more.
        if (const auto at = m_vm.where(ref)) {
            rx = at->x, ry = at->y, level = at->level;
            rz = m_walk_map.floor_height(level, rx, ry);
            found = true;
            // North is -x here, east +y; an object's front is its +Y.
            if (const auto o = m_vm_objects.find(ref); o != m_vm_objects.end() && !o->second.person && o->second.data.size() > 1) {
                ryaw = 1.5707963f - static_cast<float>(o->second.data[1] & 7) * 0.785398f;
            }
        }
    }
    if (!found) {
        hide_with_contents(id); // by something not on show: kept out of sight
        return true;
    }
    // Objects stand square to the tiles, turned a quarter at a time.
    const float yaw = std::round(ryaw / 1.5707963f) * 1.5707963f;
    const auto tile_ok = [&](int tx, int ty) {
        return tx >= 0 && ty >= 0 && tx < static_cast<int>(m_walk_map.width()) && ty < static_cast<int>(m_walk_map.height());
    };
    gfx::Mat4 local;
    switch (how) {
    case Put::At: {
        const int tx = static_cast<int>(std::floor(rx)), ty = static_cast<int>(std::floor(ry));
        if (!tile_ok(tx, ty)) return false;
        const float x = static_cast<float>(tx) + 0.5f, y = static_cast<float>(ty) + 0.5f;
        local = gfx::Mat4::translation(x, y, m_walk_map.floor_height(level, x, y)) * gfx::Mat4::rotation_z(yaw);
        break;
    }
    case Put::InFront: {
        const int tx = static_cast<int>(std::floor(rx - std::sin(yaw))), ty = static_cast<int>(std::floor(ry + std::cos(yaw)));
        if (!tile_ok(tx, ty)) return false;
        const float x = static_cast<float>(tx) + 0.5f, y = static_cast<float>(ty) + 0.5f;
        local = gfx::Mat4::translation(x, y, m_walk_map.floor_height(level, x, y)) * gfx::Mat4::rotation_z(yaw);
        break;
    }
    case Put::OnSlot: {
        // On the first spot things are put on it (a counter's top), else on top of it.
        const VmObject* o = nullptr;
        if (auto it = m_vm_objects.find(ref); it != m_vm_objects.end()) o = &it->second;
        // On a part that isn't drawn (the far end of a dining table): its
        // slots are bones of the drawn part's model, where that model has
        // them (a plate for the seats at the far end was put out of sight).
        if (!by && o) {
            if (const auto d = drawn_part(ref, m_lots[static_cast<size_t>(m_selected)].id)) by = d->pickable;
        }
        if (!by || !o) {
            hide_with_contents(id);
            return true;
        }
        // (The slots' own offsets are older units, a table's 4 up: its
        // model's bone is where the game puts things.)
        if (auto on = container_slot(*o, by->resource, slot >= 0 ? static_cast<size_t>(slot) : 0)) {
            local = by->local * *on;
        } else {
            float top = 0;
            if (auto b = m_model_bounds.find(m_instances[m_lot_contents_start + by->offset].model); b != m_model_bounds.end()) top = b->second[5];
            local = by->local * gfx::Mat4::translation(0, 0, top);
        }
        break;
    }
    case Put::Near:
    default: {
        // The nearest free tile, outward from the one it goes by without
        // going through walls: in the same room (a book dropped by a Sim
        // in a chair against a wall went into the next room, and the
        // script, which wants it in the Sim's room, asked again forever).
        const int cx = static_cast<int>(std::floor(rx)), cy = static_cast<int>(std::floor(ry));
        auto taken = [&](int tx, int ty) {
            if (!tile_ok(tx, ty) || !m_walk_map.walkable(level, tx, ty)) return true;
            for (const Walker& w : m_walkers) {
                if (w.level == level && static_cast<int>(std::floor(w.x)) == tx && static_cast<int>(std::floor(w.y)) == ty) return true;
            }
            const auto& pickables = m_lot_pickables[m_script_lot];
            for (const auto& [other, k] : m_script_pickables) {
                if (other == id || k >= pickables.size()) continue;
                const auto& levels = m_lot_levels[m_script_lot].content_level;
                const size_t offset = pickables[k].offset;
                if (offset < levels.size() && levels[offset] == kOffLot) continue;
                if (static_cast<int>(std::floor(pickables[k].local.m[12])) == tx && static_cast<int>(std::floor(pickables[k].local.m[13])) == ty) return true;
            }
            return false;
        };
        std::optional<std::array<int, 2>> spot;
        if (tile_ok(cx, cy)) {
            // Breadth first over the tiles' sides (through objects, not walls), ten tiles at most.
            const int w = static_cast<int>(m_walk_map.width());
            std::vector<uint8_t> seen(static_cast<size_t>(w) * m_walk_map.height(), 0);
            std::vector<std::array<int, 2>> ring{{cx, cy}};
            seen[static_cast<size_t>(cy) * static_cast<size_t>(w) + static_cast<size_t>(cx)] = 1;
            for (int r = 0; r < 10 && !spot && !ring.empty(); ++r) {
                // The ring's free tiles: the nearest of them.
                float best = 1e9f;
                for (const auto& t : ring) {
                    const float d = std::hypot(static_cast<float>(t[0]) + 0.5f - rx, static_cast<float>(t[1]) + 0.5f - ry);
                    if (!taken(t[0], t[1]) && d < best) best = d, spot = t;
                }
                std::vector<std::array<int, 2>> next;
                for (const auto& t : ring) {
                    for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                        const int nx = t[0] + dx, ny = t[1] + dy;
                        if (!tile_ok(nx, ny) || m_walk_map.wall_between(level, t[0], t[1], dx, dy)) continue;
                        uint8_t& s = seen[static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx)];
                        if (s) continue;
                        s = 1;
                        next.push_back({nx, ny});
                    }
                }
                ring = std::move(next);
            }
        }
        if (!spot) return false;
        const float x = static_cast<float>((*spot)[0]) + 0.5f, y = static_cast<float>((*spot)[1]) + 0.5f;
        local = gfx::Mat4::translation(x, y, m_walk_map.floor_height(level, x, y)) * gfx::Mat4::rotation_z(yaw);
        break;
    }
    }
    (void)rz;
    return show_script_object_at(id, local, level, how != Put::OnSlot);
}

bool NeighborhoodView::show_script_object_at(int16_t id, const gfx::Mat4& local, int level, bool shadows)
{
    // Shown: made the first time it's put somewhere, then moved.
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    if (m_script_lot != lot.id) {
        forget_script_objects();
        m_script_lot = lot.id;
    }
    auto& contents = m_lot_contents[lot.id];
    auto& pickables = m_lot_pickables[lot.id];
    auto& levels = m_lot_levels[lot.id];
    auto it = m_script_pickables.find(id);
    if (it == m_script_pickables.end()) {
        auto o = m_vm_objects.find(id);
        if (o == m_vm_objects.end()) return true;
        std::string model = script_object_model(o->second);
        if (model.empty()) {
            // Nothing to draw: where it is is kept for the scripts.
            const SimAntics::Place here{local.m[12], local.m[13], level};
            // One flame to a tile. The game's fire checks a tile is already
            // burning before it lights it, by what genie doesn't follow yet
            // (the burning things' flags); without that it lit the same few
            // tiles again and again, hundreds of flames deep. A second
            // flame on a tile goes out at once.
            constexpr uint32_t kFire = 0x24C95F99;
            bool burns = o->second.guid == kFire;
            if (burns) {
                for (const auto& [other, at] : m_script_places) {
                    const auto x = m_vm_objects.find(other);
                    if (other == id || x == m_vm_objects.end() || x->second.guid != kFire || at.level != here.level ||
                        std::floor(at.x) != std::floor(here.x) || std::floor(at.y) != std::floor(here.y)) {
                        continue;
                    }
                    m_vm.removing_self.push_back(id);
                    burns = false;
                    break;
                }
            }
            m_script_places[id] = here;
            if (!burns) return true;
            // A flame shows only as effects, but it's a thing to click on
            // (Extinguish) and to walk up to all the same.
            model = kFlameModel;
        }
        const int model_index = model_id(model + "_cres");
        const size_t offset = contents.size();
        const size_t at = m_lot_contents_start + offset;
        gfx::ModelInstance instance{model_index, m_lot_world * local};
        contents.push_back(instance);
        m_instances.insert(m_instances.begin() + static_cast<std::ptrdiff_t>(std::min(at, m_instances.size())), instance);
        if (m_plumbob_instance != SIZE_MAX && m_plumbob_instance >= at) ++m_plumbob_instance;
        if (levels.content_level.size() < contents.size()) levels.content_level.resize(contents.size(), -1);
        if (levels.content_spots.size() < contents.size()) levels.content_spots.resize(contents.size());
        pickables.push_back({offset, model, local, static_cast<uint16_t>(id), {}});
        it = m_script_pickables.emplace(id, pickables.size() - 1).first;
        log::debug("Showing {} ({}) at ({:.1f}, {:.1f})", id, model, local.m[12], local.m[13]);
    }
    Pickable& p = pickables[it->second];
    p.local = local;
    // Back where the lot had it: as it was saved there, not as the hand
    // held it (a wall phone's handset, hung up again upside down; the
    // scripts pose only a table phone's).
    p.as_saved = false;
    if (const auto was = m_adopted.find(id); was != m_adopted.end()) {
        const auto moving = m_animated_objects.find(static_cast<uint64_t>(static_cast<uint32_t>(lot.id)) << 32 | p.offset);
        const bool plays = moving != m_animated_objects.end() && moving->second.animation && moving->second.animation->duration_ticks > 1;
        p.as_saved = !plays && std::equal(std::begin(local.m), std::end(local.m), std::begin(was->second.local.m),
                                   [](float a, float b) { return std::abs(a - b) < 0.01f; });
        if (p.as_saved) reset_object_pose(p.offset, true);
    }
    const gfx::Mat4 shown = p.as_saved ? local * p.saved_pose : local;
    if (p.offset < contents.size()) {
        contents[p.offset].world = m_lot_world * shown;
        contents[p.offset].shadows = shadows;
    }
    if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) {
        m_instances[instance].world = m_lot_world * shown;
        m_instances[instance].shadows = shadows;
    }
    if (p.offset < levels.content_level.size()) levels.content_level[p.offset] = level;
    apply_script_material(id);
    place_contents(id, local, level);
    show_lot_view();
    return true;
}

bool NeighborhoodView::adopt_lot_object(int16_t id)
{
    if (m_script_objects.count(id)) return true;
    if (m_selected < 0) return false;
    const auto o = m_vm_objects.find(id);
    // Parts of multi-tile objects (their master id) stay as the lot has them.
    constexpr size_t kMasterId = 10;
    if (o == m_vm_objects.end() || o->second.person || o->second.definition[kMasterId] != 0) return false;
    const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
    auto& pickables = m_lot_pickables[lot];
    size_t k = 0;
    while (k < pickables.size() && pickables[k].object_id != static_cast<uint16_t>(id)) ++k;
    if (k == pickables.size()) return false;
    if (m_script_lot != lot) {
        forget_script_objects();
        m_script_lot = lot;
    }
    const auto& levels = m_lot_levels[lot].content_level;
    const size_t offset = pickables[k].offset;
    m_adopted[id] = {pickables[k].local, offset < levels.size() ? levels[offset] : 0};
    m_script_objects.insert(id);
    m_script_pickables[id] = k;
    log::debug("A script moves {} ({}), one of the lot's own objects", id, pickables[k].resource);
    return true;
}

void NeighborhoodView::number_person(VmObject& o)
{
    // Two hands and three places more, as the game saves a Sim it was running.
    // Most are saved with none, and those made here had none: a script looking
    // through a Sim's hands went round none of them. Mortimer Goth, clearing
    // the table, wasn't holding the plate he'd just picked up, so he put it
    // down on the nearest counter and left it at that.
    constexpr size_t kObjectId = 11, kLeadTile = 19, kSlotCount = 0x43;
    constexpr int16_t kSlots = 5;
    if (o.data.size() <= kSlotCount) o.data.resize(0x72, 0);
    o.data[kObjectId] = o.id;
    o.data[kLeadTile] = o.id;
    o.data[kSlotCount] = std::max(o.data[kSlotCount], kSlots);
    // Room for what scripts keep about it: one with no saved state had none.
    constexpr size_t kAttributes = 64;
    if (o.attributes.size() < kAttributes) o.attributes.resize(kAttributes, 0);
}

void NeighborhoodView::room_for_scripts(VmObject& o, const ObjectDefinition& def)
{
    constexpr size_t kAttributeCount = 58, kSlotFile = 20, kSlotCount = 0x43;
    const auto wanted = static_cast<size_t>(std::max<int>(0, static_cast<int16_t>(def.fields[kAttributeCount])));
    if (o.attributes.size() < wanted) o.attributes.resize(wanted, 0);
    if (o.data.size() <= kSlotCount) return;
    const auto slots = static_cast<int16_t>(m_behaviors.slots(def.group, def.fields[kSlotFile], 0).size());
    o.data[kSlotCount] = std::max(o.data[kSlotCount], slots);
}

void NeighborhoodView::start_object_data(VmObject& o)
{
    // What every object starts with in the game (nearly all of the 8,200 the
    // shipped lots save still have it), whatever its own Init sets later.
    struct Start { size_t field; int16_t value; };
    static constexpr Start kStarts[] = {
        {3, -1},                                    // the slot it's in: none
        {4, 1},                                     // it can stand on the floor
        {43, 10},                                   // flags burglars and fires look at, as saved
        {49, 1},                                    // how much it adds to a trash can
        {72, 255}, {73, 255}, {74, 255}, {75, 255}, // not see-through
        {78, 5},                                    // how worth a look it is
    };
    for (const auto& [field, value] : kStarts) {
        if (field < o.data.size()) o.data[field] = value;
    }
}

VmObject NeighborhoodView::new_vm_object(const ObjectDefinition& def, uint32_t guid, int16_t id)
{
    VmObject o;
    o.id = id;
    o.guid = guid;
    o.definition = def.fields;
    o.private_group = def.group;
    o.semi_group = m_behaviors.semi_global_group(def.group);
    o.definition_instance = def.instance;
    o.data.assign(0x72, 0);
    o.data[11] = o.id;
    // As many attributes as its definition asks for, all 0: a swing's scripts
    // look at one before anything has been put in it.
    constexpr size_t kAttributeCount = 58;
    o.attributes.assign(def.fields[kAttributeCount], 0);
    // (Among them that it can stand on the floor, unless its Init says otherwise.)
    start_object_data(o);
    // Its lead tile is itself (one tile): scripts go from an object to
    // its lead tile to reach the object as a whole (a social marker
    // setting itself up).
    constexpr size_t kLeadTile = 19;
    o.data[kLeadTile] = o.id;
    // How many things it can hold (scripts go round its slots by this),
    // as the lot saves it for objects already there.
    o.data[0x43] = static_cast<int16_t>(m_behaviors.slots(def.group, def.fields[20], 0).size());
    // When it was made, as the game stamps a new object: year, month and
    // day (object data 45-47), hour (24) and minute (21), from the clock
    // scripts read. A meal's Init keeps them and it goes off by its age;
    // left 0, every meal was a year old as it was made, and spoiled
    // (flies, stink) before it was eaten.
    const auto clock = [this](int g) {
        const auto it = m_vm.globals.find(g);
        return it == m_vm.globals.end() ? int16_t{0} : it->second;
    };
    o.data[45] = clock(8);
    o.data[46] = clock(7);
    o.data[47] = clock(1);
    o.data[24] = clock(0);
    o.data[21] = clock(5);
    return o;
}

void NeighborhoodView::set_up_script_hooks()
{
    m_vm.whole_of = [this](int16_t id) -> std::optional<int16_t> {
        if (const auto o = m_vm_objects.find(id); o != m_vm_objects.end() && o->second.part_of) id = o->second.part_of;
        const auto whole = m_wholes.find(id);
        return whole == m_wholes.end() ? std::nullopt : std::optional(whole->second);
    };
    m_vm.where = [this](int16_t id) -> std::optional<SimAntics::Place> {
        if (auto held = m_script_held.find(id); held != m_script_held.end()) id = held->second; // where its holder is
        if (auto part = m_virtual_parts.find(id); part != m_virtual_parts.end() && !(m_selected >= 0 && is_bought(part->second, m_lots[static_cast<size_t>(m_selected)].id))) {
            id = part->second; // by the part that was saved
        }
        for (const Walker& w : m_walkers) {
            if (static_cast<int16_t>(w.object_id) == id) return SimAntics::Place{w.x, w.y, w.level};
        }
        if (const Pickable* p = pickable_of(id)) {
            const float x = p->local.m[12], y = p->local.m[13], z = p->local.m[14];
            return SimAntics::Place{x, y, m_walk_map.level_at(x, y, z)};
        }
        if (const auto put = m_script_places.find(id); put != m_script_places.end()) return put->second;
        // A part of a multi-tile object that isn't drawn itself (the far end
        // of a dining table): its tile is the drawn part's, moved along that
        // part's own axes, so the chairs beside either end find the table.
        if (m_selected >= 0) {
            if (const auto d = drawn_part(id, m_lots[static_cast<size_t>(m_selected)].id)) {
                const gfx::Mat4& m = d->pickable->local;
                const float x = m.m[12] + static_cast<float>(d->dx) * m.m[0] + static_cast<float>(d->dy) * m.m[4];
                const float y = m.m[13] + static_cast<float>(d->dx) * m.m[1] + static_cast<float>(d->dy) * m.m[5];
                return SimAntics::Place{x, y, m_walk_map.level_at(m.m[12], m.m[13], m.m[14])};
            }
        }
        // Last, where the lot saved it (a part of a tree or a staircase that
        // isn't drawn on its own).
        if (m_selected >= 0) {
            const auto lot = m_lot_saved_spots.find(m_lots[static_cast<size_t>(m_selected)].id);
            if (lot != m_lot_saved_spots.end()) {
                if (const auto s = lot->second.find(id); s != lot->second.end()) {
                    return SimAntics::Place{s->second.x, s->second.y, m_walk_map.level_at(s->second.x, s->second.y, s->second.z)};
                }
            }
        }
        return std::nullopt;
    };
    // Objects scripts make (a plate, a marker on the floor) exist for the
    // scripts only for now: they aren't drawn.
    m_vm.create_object = [this](uint32_t guid, int16_t near) -> std::optional<int16_t> {
        (void)near;
        const ObjectDefinition* def = m_definitions.find(guid);
        if (!def) return std::nullopt;
        while (m_vm_objects.count(m_next_script_object)) --m_next_script_object;
        VmObject o = new_vm_object(*def, guid, m_next_script_object--);
        const int16_t id = o.id;
        m_vm_objects.emplace(id, std::move(o));
        m_script_objects.insert(id);
        log::debug("A script made object {} ({})", id, def->name);
        return id;
    };
    m_vm.make_parts = [this](int16_t master) {
        std::vector<int16_t> parts;
        const auto m = m_vm_objects.find(master);
        // A master (its own tile -1) with a multi-tile id, or the lead tile
        // of something just bought.
        if (m == m_vm_objects.end() || m->second.definition[10] == 0 || (m->second.definition[11] != 0xFFFF && master != m_bought_tile)) return parts;
        const VmObject lead = m->second;
        for (const uint32_t guid : m_definitions.in_group(lead.private_group)) {
            const ObjectDefinition* def = m_definitions.find(guid);
            if (!def || guid == lead.guid || def->fields[10] != lead.definition[10] || def->fields[11] == 0xFFFF) continue;
            while (m_vm_objects.count(m_next_script_object)) --m_next_script_object;
            VmObject part = lead;
            part.id = m_next_script_object--;
            part.guid = guid;
            part.definition = def->fields;
            part.definition_instance = def->instance;
            part.attributes.assign(lead.attributes.size(), 0);
            part.data[11] = part.id;
            part.data[19] = master; // its lead
            part.data[0x43] = static_cast<int16_t>(m_behaviors.slots(def->group, def->fields[20], 0).size());
            part.part_of = master;
            m_virtual_parts[part.id] = master;
            m_script_objects.insert(part.id);
            parts.push_back(part.id);
            m_vm_objects.emplace(part.id, std::move(part));
        }
        if (!parts.empty()) log::debug("A script made {} parts of {}", parts.size(), master);
        return parts;
    };
    m_vm.remove_object = [this](int16_t id) {
        // A Sim the scripts brought (a taxi's driver) leaves the lot; its
        // character stays, to be brought again.
        for (Walker& w : m_walkers) {
            if (static_cast<int16_t>(w.object_id) != id) continue;
            if (w.household) {
                // One of the family only goes when it has died (the Grim
                // Reaper's scripts take it away, having made its gravestone).
                // Left there, the Reaper found it dead again and made another
                // gravestone, for ever.
                constexpr size_t kDead = 21; // a person's attribute: 1 dead, 2 seen to
                auto o = m_vm_objects.find(id);
                if (o == m_vm_objects.end() || o->second.attributes.size() <= kDead || o->second.attributes[kDead] != 1) return;
                o->second.attributes[kDead] = 2;
                log::info("Sim {} has died and leaves the family", id);
                end_activity(w);
                leave_seat(w);
                w.overlays.clear();
                w.household = false;
                const int me = static_cast<int>(&w - m_walkers.data());
                if (m_selected_sim == me) {
                    const auto next = std::find_if(m_walkers.begin(), m_walkers.end(), [](const Walker& x) { return x.household && !x.away; });
                    select_sim(next == m_walkers.end() ? -1 : static_cast<int>(next - m_walkers.begin()));
                }
            }
            w.seated_in = 0;
            w.seat_pose = nullptr;
            place_walker(w, SimAntics::Put::Away, 0);
            return;
        }
        if (!adopt_lot_object(id) || !m_script_objects.erase(id)) return;
        m_adopted.erase(id); // gone for good
        // What played on it goes too: the flies and the stink of spoiled food
        // stayed in the air for good once it was cleaned up.
        m_vm.effect(id, false, {}, {}, {});
        hide_script_object(id);
        if (auto it = m_script_pickables.find(id); it != m_script_pickables.end()) {
            auto& pickables = m_lot_pickables[m_script_lot];
            if (it->second < pickables.size()) pickables[it->second].object_id = 0;
            m_script_pickables.erase(it);
        }
        silence_object(id);
        m_script_held.erase(id);
        m_vm_objects.erase(id);
        // A master goes with its parts.
        for (auto it = m_virtual_parts.begin(); it != m_virtual_parts.end();) {
            if (it->second != id || !m_script_objects.erase(it->first)) {
                ++it;
                continue;
            }
            silence_object(it->first);
            m_vm_objects.erase(it->first);
            std::erase(m_vm.object_ids, it->first);
            it = m_virtual_parts.erase(it);
        }
    };
    m_vm.create_neighbor = [this](int16_t neighbor) { return add_neighbor_sim(neighbor); };
    m_vm.asks_player = [this](int16_t id) {
        const Walker* w = walker_by_id(id);
        return m_food_panel && w && w->household;
    };
    m_vm.alter_budget = [this](int amount, bool add, bool test_only, int type) -> std::optional<bool> {
        if (!m_lot_funds) return std::nullopt;
        if (!add && *m_lot_funds < amount) return false;
        if (test_only) return true;
        *m_lot_funds += add ? amount : -amount;
        m_vm.globals[13] = static_cast<int16_t>(*m_lot_funds % 10000); // budget, in two halves
        m_vm.globals[14] = static_cast<int16_t>(std::min<int64_t>(*m_lot_funds / 10000, 32767));
        log::info("The family {} §{} ({}); §{} left", add ? "gets" : "pays", amount, type, *m_lot_funds);
        return true;
    };
    m_vm.place_object = [this](int16_t id, SimAntics::Put how, int16_t ref) {
        // A Sim a script placed (a clerk brought onto the lot, put by the
        // register): stood on the nearest free tile to what it's placed by.
        for (Walker& w : m_walkers) {
            if (w.object_id != static_cast<uint16_t>(id)) continue;
            return place_walker(w, how, ref);
        }
        // (A lot object is moved, not drawn a second time.)
        if (!m_script_objects.count(id) && !adopt_lot_object(id)) return true;
        return place_script_object(id, how, ref);
    };
    m_vm.room_of = [this](int16_t id) -> std::optional<int16_t> {
        auto at = m_vm.where ? m_vm.where(id) : std::nullopt;
        // A pool ladder's part in the water is down on the pool's floor, a
        // level below its others and past the edge: where its model puts a
        // Sim in the water. (Taken for a tile of the land, a Sim beside the
        // ladder was as good as in the pool already, and never got in.)
        constexpr uint32_t kPoolLadder = 0x7F585FFD;
        constexpr size_t kOnLand = 56;
        if (const auto o = m_vm_objects.find(id); at && m_selected >= 0 && o != m_vm_objects.end() && o->second.private_group == kPoolLadder &&
            o->second.definition[kOnLand] == 0) {
            if (const auto part = drawn_part(id, m_lots[static_cast<size_t>(m_selected)].id)) {
                const gfx::Vec3 water = part->pickable->local.project({0, 1.25f, 0});
                at->x = water.x;
                at->y = water.y;
            }
        }
        return at ? room_at_place(*at) : std::nullopt;
    };
    m_vm.room_value = [this](int16_t room, int index) -> std::optional<int16_t> {
        // Numbered as room_at_place does: 0 outdoors, else the level's room
        // plus 512 per level.
        const int level = room > 0 ? room / 512 : 0, local = room > 0 ? room % 512 : 0;
        switch (index) {
        case 1: return static_cast<int16_t>(room == 0 || room == kPoolRoom ? 1 : 0); // outside
        case 2: return static_cast<int16_t>(level + 1);        // level, the ground floor 1
        case 3: {                                               // area in tiles
            if (room == kPoolRoom) return static_cast<int16_t>(m_walk_map.water_tiles());
            const RoomTiles* r = room_tiles(level);
            if (!r) return std::nullopt;
            return static_cast<int16_t>(std::min<ptrdiff_t>(std::count(r->rooms.begin(), r->rooms.end(), local), 32767));
        }
        case 4: return static_cast<int16_t>(room == kPoolRoom ? 1 : 0); // a pool
        default: return std::nullopt;
        }
    };
    m_vm.change_light = [this](int16_t object, int level, int ticks) {
        constexpr float kTicksPerSecond = 30.0f;
        ScriptLight& light = m_script_lights.try_emplace(object, ScriptLight{level > 0 ? 0.0f : 1.0f, 0, 0}).first->second;
        light.goal = static_cast<float>(level) / 100.0f;
        light.per_second = ticks > 0 ? kTicksPerSecond / static_cast<float>(ticks) : 1e9f;
    };
    m_vm.object_overlay = [this](int16_t object, const std::string& name) {
        // (Of several, the last: how it's carried.)
        overlay_script_object(object, name.substr(name.rfind(',') + 1));
    };
    m_vm.sound = [this](int16_t object, bool start, const std::string& name, int16_t by) { script_sound(object, start, name, by); };
    // The scripts' outfit numbers (the global constants 0x12A list them): 0
    // everyday, 1 naked (a shower, a bath), 2 swimwear, 3 athletic, 4 formal,
    // 5 sleepwear, 8 maternity, 11 underwear; as the outfit flags a character
    // file lists outfits by.
    static constexpr auto outfit_flag = [](int16_t outfit) -> uint32_t {
        switch (outfit) {
        case 0: return 1;
        case 1: return 128;
        case 2: return 8;
        case 3: return 512;
        case 4: return 32;
        case 5: return 16;
        case 8: return 256;
        case 11: return 64;
        default: return 0;
        }
    };
    m_vm.outfit_count = [this](int16_t sim, int16_t outfit) -> std::optional<int> {
        for (const Walker& w : m_walkers) {
            if (w.object_id != static_cast<uint16_t>(sim) || w.character.empty()) continue;
            auto known = m_character_outfits.find(w.character);
            if (known == m_character_outfits.end()) known = m_character_outfits.emplace(w.character, character_outfits(w.character)).first;
            return known->second & outfit_flag(outfit) ? 1 : 0;
        }
        return std::nullopt;
    };
    m_vm.outfit = [this](int16_t sim, int16_t outfit, uint32_t uniform) {
        // The Sim shown in that outfit (as its character file lists it), or
        // in an outfit object's clothes, from now on.
        uint32_t flag = outfit_flag(outfit);
        const ObjectDefinition* clothes = uniform ? m_definitions.find(uniform) : nullptr;
        if (!flag && !clothes) {
            log::debug("Sim {}: outfit {} not known", sim, outfit);
            return;
        }
        for (Walker& w : m_walkers) {
            if (w.object_id != static_cast<uint16_t>(sim) || w.character.empty() || w.instance >= m_instances.size()) continue;
            const int id = sim_model_id(w.character, flag ? flag : 1, clothes ? clothes->group : 0);
            if (id < 0 || !m_animated_sims.contains(id)) {
                log::debug("Sim {}: no outfit {}{}", sim, outfit, clothes ? " of " + clothes->name : "");
                return;
            }
            if (w.model != id) log::debug("Sim {} changes into outfit {}{}", sim, outfit, clothes ? " of " + clothes->name : "");
            w.model = id;
            m_instances[w.instance].model = id;
        }
    };
    m_vm.effect = [this](int16_t object, bool start, const std::string& name, const std::string& bone, const SimAntics::EffectShow& show) {
        // The instance it shows as: a Sim's, or an object's on the lot.
        size_t instance = SIZE_MAX;
        for (const Walker& w : m_walkers) {
            if (w.object_id == static_cast<uint16_t>(object)) instance = w.instance;
        }
        if (instance == SIZE_MAX) {
            if (const Pickable* p = pickable_of(object)) instance = m_lot_contents_start + p->offset;
        }
        if (instance == SIZE_MAX) return;
        const std::string mine = std::format("{}:", instance);
        if (name.empty()) {
            // All on it, or those at one bone.
            if (bone.empty()) stop_lot_effect(mine + "*", true);
            std::erase_if(m_effect_bones, [&](const auto& e) {
                if (!e.first.starts_with(mine) || (!bone.empty() && e.second != bone)) return false;
                stop_lot_effect(e.first, true);
                return true;
            });
            return;
        }
        // One at each place it is started at: a stereo's notes come out of
        // both its speakers.
        const std::string of = mine + lowercase(name);
        const std::string key = bone.empty() ? of : of + "@" + lowercase(bone);
        if (start) {
            m_effect_bones[key] = bone;
            // (A bubble with another picture takes the last one's place.)
            if (show.picture >= 0) stop_lot_effect(key, false);
            start_lot_effect(key, name, bone_world(instance, effect_place(instance, name, bone)), show);
            return;
        }
        // Stopped where it was started, or wherever it plays on it.
        if (!bone.empty() && m_effect_bones.erase(key)) stop_lot_effect(key, true);
        else stop_named_effect(of, true);
    };
    m_vm.overlay = [this](int16_t sim, const SimAntics::SimOverlay& o) {
        for (Walker& w : m_walkers) {
            if (w.object_id != static_cast<uint16_t>(sim)) continue;
            // (An entry can name several that go on together: how the hand
            // grips a bag and how the arm carries it.)
            for (const std::string& name : comma_list(o.animation)) {
                const auto anim = animation(name + "_anim");
                if (!anim) continue;
                if (w.seated_in && m_script_objects.count(w.seated_in) && anim->moves_sim_root()) {
                    w.seat_pose = anim;
                    w.seat_turn = 0;
                    if (const auto rig = m_animated_sims.find(w.model); rig != m_animated_sims.end()) w.seat_turn = root_placement(rig->second.rig.skeleton, *anim, 0).yaw;
                    w.seat_time = 0; // its sounds are heard again (a taxi driver's horn)
                    log::debug("{}: Sim {} sits that way in {}", name, sim, w.seated_in);
                    continue;
                }
                lay_over(w, anim, lowercase(name), o.mirrored, o.loop, o.priority);
            }
        }
    };
    m_vm.animation_exists = [this](const std::string& name) { return has_animation(name + "_anim"); };
    m_vm.stop_overlay = [this](int16_t sim, const std::string& name) {
        for (Walker& w : m_walkers) {
            if (w.object_id != static_cast<uint16_t>(sim)) continue;
            if (w.seated_in && m_script_objects.count(w.seated_in)) w.seat_pose = nullptr;
            const std::vector<std::string> named = comma_list(lowercase(name));
            std::erase_if(w.overlays, [&](const Walker::Overlay& o) { return named.empty() || std::ranges::find(named, o.name) != named.end(); });
        }
    };
    // An interaction a script queues for a Sim (eating what it just got):
    // done once what it's doing ends, unless the player queued something.
    m_vm.push_interaction = [this](int16_t sim, int16_t object, int row, bool continuation, const std::vector<int16_t>& args) {
        Walker* who = nullptr;
        for (Walker& w : m_walkers) {
            if (static_cast<int16_t>(w.object_id) == sim) who = &w;
        }
        auto o = m_vm_objects.find(object);
        if (!who || o == m_vm_objects.end() || m_selected < 0) {
            log::info("A script can't queue interaction {} of {}: {}", row, object, who ? "it's gone" : "the Sim isn't about");
            return false;
        }
        const auto entry = m_interactions.row(o->second.private_group, o->second.semi_group, static_cast<size_t>(row), o->second.definition[ObjectInteractions::kTableField]);
        if (!entry || !entry->action) {
            log::info("A script can't queue interaction {} of {}: it has none (table {} in {:08X} or {:08X})", row, object,
                o->second.definition[ObjectInteractions::kTableField], o->second.private_group, o->second.semi_group);
            return false;
        }
        const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        size_t pick = SIZE_MAX;
        if (auto shown = m_script_pickables.find(object); shown != m_script_pickables.end()) pick = shown->second;
        for (size_t k = 0; k < pickables.size() && pick == SIZE_MAX; ++k) {
            if (static_cast<int16_t>(pickables[k].object_id) == object) pick = k;
        }
        // Not on show (a travel controller): run where the Sim stands.
        const int16_t hidden = pick >= pickables.size() ? object : int16_t{0};
        // Onto the end of the Sim's queue (one script may queue several: a
        // book each to put away), once.
        auto same = [&](const Walker::Queued& q) { return !q.walk && q.hidden == hidden && (hidden || q.object == pick) && q.tree == entry->action && q.args == args; };
        if ((who->queued && same(*who->queued)) || std::any_of(who->later.begin(), who->later.end(), same)) return true;
        log::info("A script queued {} on {} for the Sim{}", entry->name, object, who->queued ? " (after what it has queued)" : "");
        Walker::Queued q;
        q.object = hidden ? SIZE_MAX : pick;
        q.hidden = hidden;
        q.action = entry->name;
        q.tree = entry->action;
        q.args = args;
        q.autonomous = true; // not the player's: shown in the queue as the Sim's own
        constexpr uint32_t kPoolController = 0x0D103F16;
        if (hidden && o->second.guid == kPoolController) who->swim = q;
        // Pushed by an interaction on something not on show, for the same
        // Sim: that one waits for it, first.
        // (It may do so as it starts, before it's the Sim's activity.)
        const bool from_hidden = m_starting_hidden == sim ||
            (who->activity && who->activity->object == SIZE_MAX && who->activity->thread && !who->activity->thread->done);
        q.continuation = continuation && from_hidden && !who->suspended;
        if (q.continuation) {
            if (who->queued) who->later.push_front(std::move(*who->queued));
            who->queued = std::move(q);
        } else if (who->queued) {
            who->later.push_back(std::move(q));
        } else {
            who->queued = std::move(q);
        }
        return true;
    };
    // Snap: the Sim to one of an object's routing slots (exactly on the
    // spot, turned to its facing when the slot says so), into its seat, or
    // in front of it. Its next animations are played from there.
    m_vm.snap_self = [this](int16_t id, const BehaviorLibrary::RoutingSlot& slot, bool test_only) -> int {
        // Moved to where its own model marks the slot, facing the way the
        // bone does: a car driving on by its drive animation's length.
        const Pickable* p = pickable_of(id);
        if (!p) return 2;
        const auto spots = slot_spots(*p, slot);
        if (spots.empty() || !spots.front().yaw) return 1;
        const SlotSpot& to = spots.front();
        if (to.x < 0 || to.y < 0 || to.x >= static_cast<float>(m_walk_map.width()) || to.y >= static_cast<float>(m_walk_map.height())) return 4;
        if (test_only) return 0;
        const int level = m_walk_map.level_at(p->local.m[12], p->local.m[13], p->local.m[14]);
        const gfx::Mat4 local = gfx::Mat4::translation(to.x, to.y, p->local.m[14]) * gfx::Mat4::rotation_z(*to.yaw);
        return show_script_object_at(id, local, level) ? 0 : 2;
    };
    m_vm.snap_sim = [this](int16_t sim, int16_t object, SimAntics::SnapTo how, const std::optional<BehaviorLibrary::RoutingSlot>& slot) {
        Walker* w = walker_by_id(static_cast<uint16_t>(sim));
        const Pickable* p = pickable_of(object);
        // (A pool ladder's part in the water has no model of its own.)
        if (const auto part = p || m_selected < 0 ? std::nullopt : drawn_part(object, m_lots[static_cast<size_t>(m_selected)].id);
            part && is_pool_ladder(part->pickable->resource)) {
            p = part->pickable;
        }
        if (!w || !p) return true; // not on show: stays as it is
        settle_heading(*w);
        using To = SimAntics::SnapTo;
        std::vector<SlotSpot> spots;
        if (how == To::InFront) {
            const float yaw = std::atan2(p->local.m[1], p->local.m[0]);
            const float x = p->local.m[12] - std::sin(yaw), y = p->local.m[13] + std::cos(yaw);
            spots.push_back({x, y, std::nullopt});
        } else if (slot) {
            spots = slot_spots(*p, *slot);
        }
        // The spot nearest where the Sim is (it routed to one of them).
        const SlotSpot* best = nullptr;
        for (const SlotSpot& s : spots) {
            if (!best || std::hypot(s.x - w->x, s.y - w->y) < std::hypot(best->x - w->x, best->y - w->y)) best = &s;
        }
        // At a pool ladder, the part's own side, which it names first: a Sim
        // climbing in or out is moved across to it, and the climb starts from
        // the other. (Left where it was, a Sim climbed out into the pool.)
        if (!spots.empty() && is_pool_ladder(p->resource)) best = &spots.front();
        const bool turn = slot && slot->snap_to_direction() && best && best->yaw;
        if (how == To::Contained || (slot && slot->snap_target >= 0)) {
            if (turn) w->yaw = *best->yaw;
            return snap_into(*w, object, how == To::Contained ? 0 : slot->snap_target);
        }
        if (!best) return false;
        log::debug("Snapped to ({:.2f}, {:.2f}) by {}{}, {:.2f} from where it was", best->x, best->y, p->resource, turn ? ", turned to the slot" : "",
            std::hypot(best->x - w->x, best->y - w->y));
        w->x = best->x;
        w->y = best->y;
        // On the object's floor (a bath upstairs is taken upstairs).
        if (const int level = m_walk_map.level_at(p->local.m[12], p->local.m[13], p->local.m[14]); level != w->level) {
            log::info("Snapped to {} on another floor ({} from {})", p->resource, level, w->level);
            w->level = level;
        }
        w->z = m_walk_map.floor_height(w->level, w->x, w->y);
        if (turn) w->yaw = *best->yaw;
        leave_seat(*w);
        return true;
    };
    m_vm.snap_free = [this](int16_t sim, int16_t object, SimAntics::SnapTo how, const std::optional<BehaviorLibrary::RoutingSlot>& slot) {
        const Walker* w = walker_by_id(static_cast<uint16_t>(sim));
        const Pickable* p = pickable_of(object);
        if (!w || !p) return true; // not on show: nothing to say no
        using To = SimAntics::SnapTo;
        if (how == To::Contained || (slot && slot->snap_target >= 0)) return true; // into the object: its own business
        std::vector<SlotSpot> spots;
        if (how == To::InFront) {
            const float yaw = std::atan2(p->local.m[1], p->local.m[0]);
            spots.push_back({p->local.m[12] - std::sin(yaw), p->local.m[13] + std::cos(yaw), std::nullopt});
        } else if (slot) {
            spots = slot_spots(*p, *slot);
        }
        // Free unless a wall stands between the object's tile and the spot's
        // or the spot is off the lot. Objects don't count: a dining chair
        // tests its front spot, at the table, before a Sim sits.
        const int level = m_walk_map.level_at(p->local.m[12], p->local.m[13], p->local.m[14]);
        const int ox = static_cast<int>(std::floor(p->local.m[12])), oy = static_cast<int>(std::floor(p->local.m[13]));
        for (const SlotSpot& s : spots) {
            const int tx = static_cast<int>(std::floor(s.x)), ty = static_cast<int>(std::floor(s.y)), dx = tx - ox, dy = ty - oy;
            if (!dx && !dy) return true; // on the object's own tile (its seat)
            const bool beside = std::abs(dx) <= 1 && std::abs(dy) <= 1;
            if (tx < 0 || ty < 0) continue;
            if (!beside || ((!dx || !dy) ? !m_walk_map.wall_between(level, ox, oy, dx, dy)
                                          : !m_walk_map.wall_between(level, ox, oy, dx, 0) && !m_walk_map.wall_between(level, ox + dx, oy, 0, dy) &&
                                                !m_walk_map.wall_between(level, ox, oy, 0, dy) && !m_walk_map.wall_between(level, ox, oy + dy, dx, 0))) {
                return true;
            }
        }
        return false;
    };
    // Change Material: shown on objects scripts made (a chess piece made
    // white). The lot's own objects keep the look they were saved with.
    m_vm.change_material = [this](int16_t id, const std::string& material, const std::string& part) {
        if (!m_models.shared_material(material)) {
            log::debug("Object {} can't be shown in {}: no such material", id, material);
            return;
        }
        // Its screen: a TV put on a channel, or switched off.
        if (m_broadcasts.has(material)) m_broadcasts.show(id, material);
        else m_broadcasts.hide(id);
        if (m_script_objects.count(id)) {
            Materials& worn = m_script_material[id];
            if (part.empty()) worn.clear();
            worn[part] = material;
            apply_script_material(id);
            return;
        }
        // One of the lot's own where it stands: a sink left dirty or cleaned,
        // the weights on an exercise machine.
        if (m_selected < 0) return;
        const Pickable* p = pickable_of(id);
        if (!p || starts_with_ci(p->resource, "lighting")) return;
        const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
        const auto& contents = m_lot_contents[lot];
        if (p->offset >= contents.size()) return;
        m_looks_before.try_emplace(static_cast<uint64_t>(static_cast<uint32_t>(lot)) << 32 | p->offset, contents[p->offset].model);
        wear_material(lot, *p, part, material);
    };
    m_vm.snap_sim_into = [this](int16_t sim, int16_t object, int slot) {
        Walker* w = walker_by_id(static_cast<uint16_t>(sim));
        return w ? snap_into(*w, object, slot) : true;
    };
    // Snapped into a slot: a Sim's (into a hand), or an object's (onto it).
    m_vm.snap_object = [this](int16_t id, int16_t container, int slot) {
        if (!adopt_lot_object(id)) {
            log::debug("A script snapped object {} into {} (slot {}), which can't be moved", id, container, slot);
            return;
        }
        bool sim = false;
        for (const Walker& w : m_walkers) sim = sim || static_cast<int16_t>(w.object_id) == container;
        log::debug("A script snapped object {} into {} {} (slot {}{}{})", id, sim ? "Sim" : "object", container, slot,
            m_event_bone.empty() ? "" : ", bone ", m_event_bone);
        place_script_object(id, sim ? SimAntics::Put::Held : SimAntics::Put::OnSlot, container, slot);
        // Whatever it took the place of (a platter swapped for the food on
        // it) is no longer held: out of sight until a script puts it somewhere.
        for (auto it = m_script_held.begin(); it != m_script_held.end();) {
            auto o = m_vm_objects.find(it->first);
            if (it->first != id && (o == m_vm_objects.end() || o->second.container != it->second)) {
                hide_script_object(it->first);
                m_script_held_bone.erase(it->first);
                it = m_script_held.erase(it);
            } else {
                ++it;
            }
        }
    };
}

std::optional<NeighborhoodView::FoodRequest> NeighborhoodView::food_request() const
{
    if (m_selected < 0) return std::nullopt;
    for (const Walker& w : m_walkers) {
        if (!w.activity || !w.activity->thread || w.activity->thread->done) continue;
        const SimAntics::Wait& wait = w.activity->thread->wait;
        if (wait.kind == SimAntics::WaitKind::Food) return FoodRequest{wait.food[0], wait.food[1], wait.food[2], wait.food[3]};
    }
    return std::nullopt;
}

void NeighborhoodView::answer_food(int units)
{
    for (Walker& w : m_walkers) {
        if (!w.activity || !w.activity->thread || w.activity->thread->done) continue;
        SimAntics::Thread& t = *w.activity->thread;
        if (t.wait.kind != SimAntics::WaitKind::Food) continue;
        if (auto me = m_vm_objects.find(t.me); me != m_vm_objects.end() && !me->second.temps.empty()) {
            me->second.temps[0] = static_cast<int16_t>(std::clamp(units, 0, 32767));
        }
        log::info("{}: {}", w.activity->name, units < 0 ? "no food bought" : std::format("{} units of food", units));
        m_vm.finish_wait(t, units >= 0);
        follow_script(w);
        return;
    }
}

void NeighborhoodView::follow_script(Walker& w)
{
    constexpr double kTicksPerSecond = 30.0;
    for (int guard = 0; guard < 64 && w.activity && w.activity->thread; ++guard) {
        Activity& a = *w.activity;
        SimAntics::Thread& t = *a.thread;
        if (t.done) {
            log::info("{}: its script ended{} ({} animations, {} instructions taken to succeed{}{})", a.name,
                t.error.empty() ? "" : " early", t.animations, t.assumed, t.error.empty() ? "" : ": ", t.error);
            sweep_activity_ended(w, a, t.error.empty() ? std::string("ended") : "ended early: " + t.error, static_cast<int>(t.animations),
                static_cast<int>(t.assumed), t.assumed_reasons);
            for (const std::string& r : t.assumed_reasons) log::debug("  taken to succeed: {}", r);
            // A script that ends with the Sim got into something (sitting,
            // lying down) leaves it there, as in the game, until it's asked
            // to do something else.
            // (Seated by a get-in earlier on counts too: eating at a table
            // ends with the Sim still in its chair.)
            // (So does playing on a sofa, whose last bounce sits the Sim down
            // and snaps it into the seat with no get-in: the Sim stood up
            // inside the sofa.)
            if (!a.seated && w.seated_in) a.seated = sat_down(w);
            if (!a.seated && w.seated_in && m_sweep) {
                const Pickable* seat = pickable_of(w.seated_in);
                sweep_note("left in a seat with no way up", std::format("{} after {}", seat ? seat->resource : "?", a.animation_name));
            }
            const bool seated = a.placed && !a.plan.steps.empty() &&
                (a.seated || lowercase(a.plan.steps.back().sim_animation).find("getin") != std::string::npos);
            if (seated && a.animation) {
                a.holding = true;
                a.animation_wait = false;
                a.time = a.animation->seconds();
                // Asked to stop: the script ends with the Sim still seated;
                // get up, then do what was asked.
                if (!t.interrupted || get_up(w)) return;
            }
            end_activity(w);
            return;
        }
        a.animation_wait = false;
        a.wait_left = 0;
        switch (t.wait.kind) {
        case SimAntics::WaitKind::Animate:
            if (play_script_animation(w, t.wait.animation)) return;
            break;
        case SimAntics::WaitKind::Ticks:
        case SimAntics::WaitKind::Idle: a.wait_left = std::max(1, t.wait.ticks) / kTicksPerSecond; return;
        case SimAntics::WaitKind::Route:
            a.no_route = false;
            if (stops_routing(w)) {
                m_vm.finish_wait(t, false);
                continue;
            }
            if (route_to_slot(w, t.wait)) {
                a.routing = true;
                return;
            }
            break;
        case SimAntics::WaitKind::Food:
        case SimAntics::WaitKind::Question: return; // until the player answers
        case SimAntics::WaitKind::None: break;
        }
        m_vm.finish_wait(t, !(t.wait.kind == SimAntics::WaitKind::Route && a.no_route));
    }
}

std::vector<NeighborhoodView::SlotSpot> NeighborhoodView::slot_spots(const Pickable& p, const BehaviorLibrary::RoutingSlot& slot, bool* marked)
{
    std::vector<SlotSpot> out;
    if (marked) *marked = false;
    const float ox = p.local.m[12], oy = p.local.m[13];
    const float yaw = std::atan2(p.local.m[1], p.local.m[0]); // the object's front is its +Y
    // Which way to face there.
    auto facing_at = [&](float x, float y) -> std::optional<float> {
        switch (slot.facing) {
        case -3: return std::nullopt;
        case -2: return std::atan2(-(ox - x), oy - y);
        case -1: return std::atan2(ox - x, -(oy - y));
        default: return yaw - static_cast<float>(slot.facing & 7) * 0.785398f;
        }
    };
    // The bones the object's model marks for the slot: exactly where to
    // stand, facing the way the bone does (its +Y).
    if (!slot.bones.empty()) {
        std::string error;
        if (const auto model = m_models.load(p.resource + "_cres", error)) {
            for (const std::string& bone : slot.bones) {
                const auto node = model->nodes.find(bone);
                if (node == model->nodes.end()) continue;
                const float* t = node->second.t;
                const float* q = node->second.q;
                // (Right on the object, with a distance to keep: the middle of
                // the ring to stand on. The bills on a table are reached so.)
                if (slot.min_proximity > 0.5f && std::hypot(t[0], t[1]) < 0.05f) continue;
                const gfx::Vec3 at = p.local.project({t[0], t[1], 0});
                const gfx::Vec3 ahead = p.local.project({t[0] + 2 * (q[0] * q[1] - q[3] * q[2]), t[1] + 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 0});
                out.push_back({at.x, at.y, std::atan2(-(ahead.x - at.x), ahead.y - at.y), static_cast<int>(&bone - slot.bones.data())});
            }
        }
        if (!out.empty()) {
            if (marked) *marked = true;
            return out;
        }
    }
    // Its offset from the object.
    if (std::abs(slot.x) > 1e-3f || std::abs(slot.y) > 1e-3f) {
        const gfx::Vec3 spot = p.local.project({slot.x, slot.y, 0});
        out.push_back({spot.x, spot.y, facing_at(spot.x, spot.y)});
        return out;
    }
    // Round the object at the slot's distance, on the sides it allows
    // (front first, then the sides, then behind).
    float reach = 0.5f;
    if (auto bounds = p.offset == SIZE_MAX ? m_model_bounds.end() : m_model_bounds.find(m_instances[m_lot_contents_start + p.offset].model); bounds != m_model_bounds.end()) {
        const auto& bb = bounds->second;
        reach = std::clamp(std::max({-bb[0], bb[3], -bb[1], bb[4]}), 0.5f, 3.0f);
    }
    const uint32_t sides = slot.flags & 0xFF; // none: any side
    static constexpr int kOrder[8] = {0, 1, 7, 2, 6, 3, 5, 4};
    const float dist = std::max(slot.optimal_proximity, std::min(reach + 0.5f, std::max(slot.max_proximity, 1.0f)));
    for (int k : kOrder) {
        if (sides && !((sides >> k) & 1)) continue;
        const float angle = yaw - static_cast<float>(k) * 0.785398f;
        const float gx = ox - std::sin(angle) * dist, gy = oy + std::cos(angle) * dist;
        out.push_back({gx, gy, facing_at(gx, gy)});
    }
    return out;
}

void NeighborhoodView::note_route_slot(const Walker& w, int slot, int index)
{
    // The Sim's person data the scripts read: the routing slot it went to
    // (37) and which of the slot's spots (38, "route multi slot index").
    // A chair's get-in picks its animation and its side by the spot: the
    // one for standing at the chair's front right, played mirrored for the
    // front left. (Never set, every chair took the same side.)
    auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
    if (o == m_vm_objects.end()) return;
    auto& data = o->second.person_data;
    // And 55, "route start slot": the same spot again, which a chair's
    // Stand goes back out by (spot k of its all-sides slot is its slot k+1,
    // that side alone). Unset, every chair let the Sim out at its front,
    // into the desk or table.
    if (data.size() <= 55) data.resize(56, 0);
    data[37] = static_cast<int16_t>(slot);
    data[38] = static_cast<int16_t>(std::max(index, 0));
    data[55] = static_cast<int16_t>(std::max(index, 0));
    log::debug("Route slot {}, spot {}", slot, index);
}

bool NeighborhoodView::route_to_slot(Walker& w, const SimAntics::Wait& wait)
{
    if (m_selected < 0) return false;
    // One part of a bigger object may have no model of its own (the far half
    // of a dining table): serving it, a Sim stands by the part that's drawn,
    // whose model has both parts' spots.
    auto part = drawn_part(wait.object, m_lots[static_cast<size_t>(m_selected)].id);
    // By a Sim (another, or itself: a step away from where it is), at one of
    // the slots every object shares.
    Pickable person;
    if (const Walker* other = !part && wait.shared ? walker_by_id(static_cast<uint16_t>(wait.object)) : nullptr) {
        person.offset = SIZE_MAX;
        person.object_id = other->object_id;
        person.local = gfx::Mat4::translation(other->x, other->y, other->z) * gfx::Mat4::rotation_z(other->yaw);
        part = DrawnPart{&person, 0, 0};
    }
    if (!part) return false; // something not on show: carry on
    // Something to sit or lie on: a Sim in it gets up before it walks.
    bool seat = false;
    if (auto o = m_vm_objects.find(wait.object); o != m_vm_objects.end()) {
        for (uint32_t g : {o->second.private_group, o->second.semi_group}) {
            if (!g) continue;
            for (const std::string& n : text_list(g, 0x81)) seat = seat || lowercase(n).find("getin") != std::string::npos;
        }
    }
    // (Not to a seat's, whose scripts choose between the parts and go on to
    // something else: a Sim with a book went to and fro between a loveseat's
    // two seats when it could sit in neither. To a table's it's a must: a
    // helping was put down at the far half from across the kitchen.)
    if (!wait.exact && seat && !pickable_of(wait.object)) return false;
    Pickable here = *part->pickable;
    const gfx::Vec3 stands = here.local.project({static_cast<float>(part->dx), static_cast<float>(part->dy), 0});
    here.local.m[12] = stands.x;
    here.local.m[13] = stands.y;
    const Pickable* p = &here;
    Activity& a = *w.activity;
    const float ox = p->local.m[12], oy = p->local.m[13], oz = p->local.m[14];
    const float yaw = std::atan2(p->local.m[1], p->local.m[0]); // the object's front is its +Y
    const int level = m_walk_map.level_at(ox, oy, oz);
    float reach = 0.5f;
    if (auto bounds = p->offset == SIZE_MAX ? m_model_bounds.end() : m_model_bounds.find(m_instances[m_lot_contents_start + p->offset].model); bounds != m_model_bounds.end()) {
        const auto& bb = bounds->second;
        reach = std::clamp(std::max({-bb[0], bb[3], -bb[1], bb[4]}), 0.5f, 3.0f);
    }
    const BehaviorLibrary::RoutingSlot slot = wait.spot.value_or(BehaviorLibrary::RoutingSlot{});
    const uint32_t sides = slot.flags & 0xFF; // none: any side
    const bool offset = std::abs(slot.x) > 1e-3f || std::abs(slot.y) > 1e-3f;
    // The spots the slot puts a Sim, exactly where the object's
    // animations are made for a Sim to stand, and whether they are the
    // spots its model marks.
    using Spot = SlotSpot;
    bool is_marked = false;
    std::vector<Spot> slot_places = slot_spots(*part->pickable, slot, &is_marked);
    if (!is_marked) slot_places = slot_spots(here, slot, nullptr);
    const std::vector<Spot> marked = is_marked ? slot_places : std::vector<Spot>{};
    // Where the Sim's root is now (a pose it's in counts).
    float sx = w.x, sy = w.y, syaw = w.yaw;
    if (a.animation) {
        const gfx::Mat4 at = m_lot_world.inverse() * sim_root_world(w);
        sx = at.m[12];
        sy = at.m[13];
        syaw = std::atan2(-at.m[4], at.m[5]);
    }
    // Which way to face once there.
    auto facing_at = [&](float x, float y) -> std::optional<float> {
        switch (slot.facing) {
        case -3: return std::nullopt;
        case -2: return std::atan2(-(ox - x), oy - y);
        case -1: return std::atan2(ox - x, -(oy - y));
        default: return yaw - static_cast<float>(slot.facing & 7) * 0.785398f;
        }
    };
    // Already there: within reach, on a side the slot allows.
    // The game's own slot says how far; without one, near enough to reach it.
    const float near = (wait.spot ? slot.max_proximity : std::max(slot.max_proximity, reach + 0.5f)) + 0.6f;
    const float d = std::hypot(sx - ox, sy - oy);
    bool there = w.level == level;
    const Spot* on = nullptr; // the marked spot the Sim is on
    // (In a pose, seated say, the Sim is on the object, not on a spot by it:
    // judged by distance as below.)
    if (there && !marked.empty() && !a.animation) {
        for (const Spot& m : marked) {
            if (std::hypot(sx - m.x, sy - m.y) < 0.35f) on = &m;
        }
        there = on != nullptr;
    } else if (there && a.animation && (a.seated || seat)) {
        // Seated (or lying down), or just up from it: a Sim can't route from
        // there, so it gets up and walks to the spot, as the game has it
        // (the chair's scripts then seat it again; left where it is, they
        // would ask again and again).
        there = false;
    } else if (there && std::any_of(marked.begin(), marked.end(), [&](const Spot& m) { return std::hypot(sx - m.x, sy - m.y) < 0.35f; })) {
        // In a pose right on a spot the model marks (playing pinball, which
        // is played from further off than its slot's distance): it's there.
    } else if (there && wait.exact && !marked.empty()) {
        there = false; // from putting one plate down to the next place
    } else if (there && offset) {
        const gfx::Vec3 spot = p->local.project({slot.x, slot.y, 0});
        there = std::hypot(sx - spot.x, sy - spot.y) < 0.35f;
    } else if (there) {
        there = d <= near && d >= std::max(0.0f, slot.min_proximity - 0.5f);
        if (there && sides && d > 0.05f) {
            // The side the Sim is on, in eighths round from the object's front (clockwise).
            const float bearing = std::atan2(-(sx - ox), sy - oy);
            const int eighth = static_cast<int>(std::lround(std::remainder(yaw - bearing, 6.28318531f) / 0.785398f)) & 7;
            there = (sides >> eighth) & 1;
        }
    }
    if (there) {
        if (!a.job) { // (a job looks where it is again and again)
            log::debug("{}: already at its slot {} ({:.2f} from the object; reach {:.2f}, slot {:.2f}-{:.2f}, sides {:X})", a.name, wait.slot, d,
                reach, slot.min_proximity, slot.max_proximity, sides);
        }
        if (a.animation) {
            // In a pose: stay in it. Unless it left the Sim, standing, with
            // its back to where it should face: a child that takes a phone
            // off a counter steps down from its stool turned round, and hung
            // up behind it.
            const auto f = w.seated_in || a.seated ? std::nullopt : facing_at(sx, sy);
            const gfx::Mat4 body = m_lot_world.inverse() * sim_root_world(w);
            const float turned = std::atan2(-body.m[4], body.m[5]);
            constexpr float kBack = 2.0f;
            if (!f || std::fabs(std::remainder(*f - turned, 6.28318531f)) < kBack || std::hypot(body.m[12] - w.x, body.m[13] - w.y) > 0.3f) return false;
            a.animation = nullptr;
            w.yaw = turned;
            w.pending_turn = 0;
            place_walker(w);
            w.face = true;
            w.face_yaw = *f;
            return true;
        }
        a.on_spot = on != nullptr;
        note_route_slot(w, wait.slot, on ? on->index : -1);
        if (on) {
            // Right on it, as the game puts a Sim that has got there.
            w.x = sx = on->x;
            w.y = sy = on->y;
            place_walker(w);
        }
        if (auto f = on ? on->yaw : facing_at(sx, sy); f && std::abs(std::remainder(*f - syaw, 6.28318531f)) > 0.02f) {
            w.face = true;
            w.face_yaw = *f;
            return true;
        }
        return false;
    }
    // Where to stand: the slot's spot, or a spot at its distance on a side
    // it allows (front first, then the sides, then behind).
    // (A shared slot has a range: from the best distance out to its furthest,
    // the first with a way to it. Not where another Sim stands.)
    a.on_spot = is_marked;
    const auto taken = [&](const Spot& s) {
        return std::any_of(m_walkers.begin(), m_walkers.end(), [&](const Walker& o) {
            return &o != &w && o.level == level && o.object_id != static_cast<uint16_t>(wait.object) && std::hypot(o.x - s.x, o.y - s.y) < 0.4f;
        });
    };
    const bool swims = m_walk_map.water(w.level, static_cast<int>(std::floor(sx)), static_cast<int>(std::floor(sy)));
    std::vector<LotWalkMap::Waypoint> best;
    std::optional<float> best_yaw;
    int best_index = -1;
    float best_length = 1e9f;
    BehaviorLibrary::RoutingSlot ring = slot;
    std::vector<Spot> spots = slot_places;
    for (size_t k = 0;; ++k) {
        if (k == spots.size()) {
            if (!wait.shared || !best.empty() || offset || ring.optimal_proximity + 1 > slot.max_proximity) break;
            ring.optimal_proximity += 1;
            for (const Spot& s : slot_spots(here, ring, nullptr)) spots.push_back(s);
            if (k == spots.size()) break;
        }
        const Spot spot = spots[k];
        if (wait.shared && taken(spot)) continue;
        const float gx = spot.x, gy = spot.y;
        if (gx < 0 || gy < 0 || gx >= static_cast<float>(m_walk_map.width()) || gy >= static_cast<float>(m_walk_map.height())) continue;
        // A small object's spot can sit just inside its own tile (the
        // indoor trash can's is 5 cm in): walk to the edge of the free
        // tile beside it, then step onto the spot. Only its own: a spot in
        // a tile something else takes can't be stood on (a mirror's spot
        // right under it, where a sink stands, isn't; its scripts go on to
        // the spot in front of the sink).
        float tx = gx, ty = gy;
        bool step_in = false;
        if (swims && !m_walk_map.water(level, static_cast<int>(gx), static_cast<int>(gy))) continue; // out of the pool only by a ladder's script
        if (!swims && !m_walk_map.walkable(level, static_cast<int>(gx), static_cast<int>(gy))) {
            const bool own_tile = static_cast<int>(gx) == static_cast<int>(std::floor(ox)) && static_cast<int>(gy) == static_cast<int>(std::floor(oy)) &&
                                  footprint_of(p->resource + "_cres").has_value();
            const int cx = static_cast<int>(gx), cy = static_cast<int>(gy);
            const float fx = gx - static_cast<float>(cx), fy = gy - static_cast<float>(cy);
            // (A spot its model marks is stood on however far in: the
            // urinal's is near the middle of the tile it hangs over.)
            const float kEdge = is_marked ? 0.5f : 0.25f;
            constexpr float kInside = 0.02f;
            // (On the very line between a free tile and another thing's, the
            // spot beside a chair at a table is stood on from the free side.)
            float closest = own_tile ? kEdge : 0.06f;
            const std::array<std::array<float, 3>, 4> sides4{{{-1, 0, fx}, {1, 0, 1 - fx}, {0, -1, fy}, {0, 1, 1 - fy}}};
            for (const auto& [dx, dy, dist] : sides4) {
                const int nx = cx + static_cast<int>(dx), ny = cy + static_cast<int>(dy);
                if (dist > closest || nx < 0 || ny < 0 || !m_walk_map.walkable(level, nx, ny)) continue;
                closest = dist;
                tx = dx < 0 ? static_cast<float>(cx) - kInside : dx > 0 ? static_cast<float>(cx + 1) + kInside : gx;
                ty = dy < 0 ? static_cast<float>(cy) - kInside : dy > 0 ? static_cast<float>(cy + 1) + kInside : gy;
                step_in = true;
            }
            if (!step_in) continue;
        }
        auto path = m_walk_map.find_path(w.level, {sx, sy}, level, {tx, ty});
        if (path.empty()) continue;
        // (It leads as near as it can: not there, that's no way there. A Sim
        // that stopped in front of a sofa whose free side was walled in got
        // into it from that side, a tile away.)
        const auto& end = path.back();
        const bool same_tile = std::floor(end.x) == std::floor(tx) && std::floor(end.y) == std::floor(ty);
        if (end.level != level || (!same_tile && std::hypot(end.x - tx, end.y - ty) > 0.3f)) continue;
        if (step_in) path.push_back({gx, gy, path.back().z, path.back().level, false});
        float length = 0, px = sx, py = sy;
        for (const auto& wp : path) {
            length += std::hypot(wp.x - px, wp.y - py);
            px = wp.x;
            py = wp.y;
        }
        if (length < best_length) {
            best = std::move(path);
            best_yaw = spot.yaw;
            best_index = spot.index;
            best_length = length;
        }
    }
    if (best.empty()) {
        // As in the game, the script hears it failed (and takes its "can't
        // get there" branch). Carrying on from here put a Sim in the bath
        // upstairs while she stood downstairs.
        log::info("{}: no way to its slot {}; the script is told it failed", a.name, wait.slot);
        a.no_route = true;
        return false;
    }
    note_route_slot(w, wait.slot, best_index);
    // Seated (or lying down): get up first, then walk.
    if (a.seated && !a.standing_to_route) {
        SimAntics::PlanStep out = *a.seated;
        auto swap = get_out_name;
        if (swap(out.sim_animation)) {
            if (!out.object_animation.empty() && !swap(out.object_animation)) out.object_animation.clear();
            a.placed = true;
            if (play_script_animation(w, out)) {
                log::info("{}: getting up ({}) to walk to its slot {}", a.name, out.sim_animation, wait.slot);
                a.animation_wait = false;
                a.standing_to_route = true;
                return true;
            }
        }
        a.seated.reset();
    }
    // Leave any pose the Sim is in where it is, and walk.
    if (a.animation) {
        w.x = sx;
        w.y = sy;
        w.yaw = syaw;
        w.pending_turn = 0;
        leave_seat(w);
        a.animation = nullptr;
        a.time = 0;
        place_walker(w);
    } else {
        // (A turn left from what it did before this: a Sim up from an armchair
        // for its taxi made it at the taxi's door, and got in backwards.)
        settle_heading(w);
    }
    log::info("{}: walking to its slot {} ({:.1f} tiles)", a.name, wait.slot, best_length);
    log::debug("{}: to ({:.2f}, {:.2f}){} by {} at ({:.2f}, {:.2f}) facing {:.0f}{}", a.name, best.back().x, best.back().y,
        best_yaw ? std::format(", to face {:.0f}", *best_yaw * 57.2958f) : std::string{}, p->resource, p->local.m[12], p->local.m[13],
        std::atan2(p->local.m[1], p->local.m[0]) * 57.2958f, is_marked ? " (a spot its model marks)" : "");
    if (!w.walking()) w.walk_time = 0;
    w.pending_tree = 0;
    w.path = std::move(best);
    w.from = {w.x, w.y, w.z, w.level, false};
    w.next = 0;
    w.face = best_yaw.has_value();
    w.face_yaw = best_yaw.value_or(0);
    return true;
}

namespace {
// An object's half of what a Sim of some age does with it ("o2a-", "o2c-").
bool is_object_half(const std::string& name) { return starts_with_ci(name, "o2") && name.size() > 4 && name[3] == '-'; }
} // namespace

std::pair<std::string, bool> NeighborhoodView::played_by(const Walker& w, const std::string& name, bool mirrored)
{
    // Scripts name the adult animations; children and toddlers have their own.
    // (Teens and elders do as adults where their own lists don't say.)
    char age = 'a';
    if (auto sim = m_animated_sims.find(w.model); sim != m_animated_sims.end()) age = sim->second.rig.age;
    const char letter = age == 'b' ? 'a' : age;
    // (The Sim's, "a2o-" or "a-", or an object's half, "o2a-".)
    const size_t at = starts_with_ci(name, "o2") ? 2 : 0;
    if (letter == 'a' || name.size() < at + 2 || (name[at] != 'a' && name[at] != letter)) return {name, mirrored};
    if (at == 0 && name[1] != '-' && name[1] != '2') return {name, mirrored};
    std::string own = name;
    own[at] = letter;
    if ((age == 't' || age == 'e') && name[at] == 'a') return {name, mirrored};
    if (has_animation(own + "_anim")) return {own, mirrored};
    // A child gets into a chair from its left ("getIn-W") where an adult is
    // drawn doing so from the right ("getIn-E"), and the child's lists name
    // the right all the same: its own the other way round. (An adult's left
    // a child's legs reaching through the front of an armchair.)
    for (const auto& [from, to] : {std::pair{"-E", "-W"}, std::pair{"-W", "-E"}}) {
        std::string other = own;
        const size_t side = other.find(from);
        if (side == std::string::npos || (side + 2 < other.size() && other[side + 2] != '-')) continue;
        other.replace(side, 2, to);
        if (has_animation(other + "_anim")) return {other, !mirrored};
    }
    // Its own list may name one it doesn't have.
    if (name[at] == letter) {
        own[at] = 'a';
        if (has_animation(own + "_anim")) return {own, mirrored};
    }
    return {name, mirrored};
}

bool NeighborhoodView::play_script_animation(Walker& w, const SimAntics::PlanStep& asked)
{
    Activity& a = *w.activity;
    SimAntics::Plan one;
    one.steps.push_back(asked);
    // (A live script picked the get-in for the slot the Sim reached itself.)
    const SimAntics::PlanStep& st = one.steps.front();
    // The object's part, on whichever object the script named.
    double object_seconds = 0;
    if (!st.object_animation.empty()) {
        const auto [name, mirrored] = played_by(w, st.object_animation, st.mirrored);
        update_script_graphics();
        if (const Pickable* p = animated_object(pickable_of(st.object), name, w)) {
            if (play_object_animation(p->offset, p->resource, name, false, mirrored, st.backwards)) {
                if (auto anim = animation(name + "_anim")) object_seconds = anim->seconds();
            }
        }
    }
    if (st.sim_animation.empty()) {
        if (!st.object_animation.empty()) a.object_half = st;
        // Only the object moves: the Sim holds its pose meanwhile. An
        // object's half of a pair (o2a-fridge-get-start) doesn't hold the
        // script up: the Sim's half follows at once and the two play together.
        // Nor do flowers, wilting for seven seconds after too much water: the
        // Sim stood there with the can gone.
        const bool flowers = starts_with_ci(st.object_animation, "o-flowers");
        if (object_seconds <= 0 || flowers || st.on_its_own || is_object_half(st.object_animation)) return false;
        a.wait_left = object_seconds;
        return true;
    }
    a.plan.steps.push_back(st);
    a.step = a.plan.steps.size() - 1;
    if (const std::string l = lowercase(st.sim_animation); l.find("getin") != std::string::npos) {
        a.seated = st;
        if (st.object_animation.empty() && a.object_half && a.object_half->object == st.object &&
            lowercase(a.object_half->object_animation).find("getin") != std::string::npos) {
            a.seated->object_animation = a.object_half->object_animation;
        }
    }
    else if (l.find("getout") != std::string::npos) a.seated.reset();
    const auto [played, mirrored] = played_by(w, st.sim_animation, st.mirrored);
    auto anim = animation(played + "_anim");
    if (!anim) {
        log::debug("Animation {} not found; skipped", st.sim_animation);
        return false;
    }
    a.animating = st.object;
    start_sim_animation(w, anim, lowercase(played), mirrored, st.ik_object, st.ik_jig, st.ik_jig_slot);
    a.time = 0;
    a.looping = false;
    a.holding = false;
    a.animation_wait = true;
    m_instances[w.instance].world = a.anchor;
    return true;
}

void NeighborhoodView::begin_step(Walker& w)
{
    if (!w.activity) return;
    Activity& a = *w.activity;
    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
    const Pickable* p = a.object < pickables.size() ? &pickables[a.object] : nullptr;
    a.animation = nullptr;
    a.time = 0;
    while (a.step < a.plan.steps.size()) {
        const SimAntics::PlanStep& st = a.plan.steps[a.step];
        const bool last = a.step + 1 == a.plan.steps.size();
        const bool loop = last && !a.plan.complete;
        if (!st.object_animation.empty() && p) {
            const auto [name, mirrored] = played_by(w, st.object_animation, st.mirrored);
            if (const Pickable* on = animated_object(p, name, w)) play_object_animation(on->offset, on->resource, name, loop, mirrored);
        }
        if (!st.sim_animation.empty()) {
            const auto [played, mirrored] = played_by(w, st.sim_animation, st.mirrored);
            if (auto anim = animation(played + "_anim")) {
                const std::string lower = lowercase(played);
                start_sim_animation(w, anim, lower, mirrored, st.ik_object, st.ik_jig, st.ik_jig_slot);
                // A plan cut off while repeating loops its last animation;
                // one cut off after getting into place holds its last pose.
                a.looping = loop && lower.find("loop") != std::string::npos;
                // Getting into a chair or bed ends in a pose to stay in.
                a.holding = last && lower.find("getin") != std::string::npos;
                m_instances[w.instance].world = a.anchor;
                return;
            }
            log::debug("Animation {} not found; skipped", st.sim_animation);
        }
        ++a.step;
    }
    end_activity(w);
}

namespace {
// A root placement as a transform: where the Sim stands and which way it faces.
gfx::Mat4 root_matrix(const RootPlacement& r) { return gfx::Mat4::translation(r.x, r.y, 0) * gfx::Mat4::rotation_z(r.yaw); }
} // namespace

gfx::Mat4 NeighborhoodView::sim_root_world(const Walker& w) const
{
    const gfx::Mat4& world = m_instances[w.instance].world;
    if (!w.activity || !w.activity->animation) return world;
    auto sim = m_animated_sims.find(w.model);
    if (sim == m_animated_sims.end()) return world;
    const Animation& anim = *w.activity->animation;
    const double t = std::min(w.activity->time, static_cast<double>(anim.seconds()));
    RootPlacement r = root_placement(sim->second.rig.skeleton, anim, static_cast<float>(t / Animation::kSecondsPerTick));
    if (w.activity->mirrored) r = mirrored(r);
    return r.found ? world * root_matrix(r) : world;
}

void NeighborhoodView::lay_over(Walker& w, std::shared_ptr<const Animation> anim, const std::string& name, bool mirrored, bool loop, int priority)
{
    Walker::Overlay o;
    o.name = name;
    o.mirrored = mirrored;
    o.loop = loop;
    o.priority = priority;
    o.carry = name.find("carry") != std::string::npos;
    // (One that moves the whole body, writing in a diary sitting down,
    // plays only over the pose the script left her in.)
    o.whole_body = anim->moves_sim_root();
    o.since = m_animation_time;
    o.animation = std::move(anim);
    // In place of itself; and one way to hold things at a time.
    std::erase_if(w.overlays, [&](const Walker::Overlay& was) { return was.name == o.name || (was.carry && o.carry); });
    const auto at = std::upper_bound(w.overlays.begin(), w.overlays.end(), o.priority, [](int p, const Walker::Overlay& x) { return p < x.priority; });
    log::debug("{}{}: laid over what the Sim does (priority {}{})", name, mirrored ? " (mirrored)" : "", priority, loop ? "" : ", once");
    w.overlays.insert(at, std::move(o));
}

void NeighborhoodView::end_overlays()
{
    for (Walker& w : m_walkers) {
        // Nothing in its hands any more (the glass it drank from is gone, the
        // script that would have put it down with it): it no longer carries.
        const auto me = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        // (Its hands are its slots 0 and 1; hats and the like are in others.)
        const auto hand = [&](size_t k) { return me->second.slot_contents.size() > k && me->second.slot_contents[k] != 0; };
        if (!w.overlays.empty() && me != m_vm_objects.end() && !hand(0) && !hand(1)) {
            constexpr double kSoon = 0.5; // (taken in the same breath as the pose starts)
            std::erase_if(w.overlays, [&](const Walker::Overlay& o) {
                if (!(o.carry || o.name.ends_with("-grasp")) || m_animation_time - o.since < kSoon) return false;
                log::debug("{}: ended, nothing is held", o.name);
                return true;
            });
        }
        // Played once through: gone, and its script hears so (what it does
        // then may lay another).
        std::vector<std::string> ended;
        std::erase_if(w.overlays, [&](const Walker::Overlay& o) {
            if (o.loop || o.animation->duration_ticks <= 1 || m_animation_time - o.since < o.animation->seconds()) return false;
            ended.push_back(o.name);
            return true;
        });
        for (const std::string& name : ended) m_vm.overlay_ran_out(static_cast<int16_t>(w.object_id), name);
    }
}

void NeighborhoodView::start_sim_animation(Walker& w, std::shared_ptr<const Animation> next, const std::string& name, bool mirrored,
    int16_t ik_object, int16_t ik_jig, int ik_jig_slot)
{
    Activity& a = *w.activity;
    // Its hand targets' objects, also for one played over the last pose (a
    // seated Sim reaching for a chess piece).
    a.ik_object = ik_object;
    a.ik_jig = ik_jig;
    a.ik_jig_slot = ik_jig_slot;
    a.ik_jig_world.reset();
    if (name == "a2a-cashregister-purchaseitem-purchaser") {
        const bool basket = std::ranges::any_of(m_vm_objects, [&](const auto& o) {
            return o.second.guid == kShoppingBasket && o.second.container == w.object_id;
        });
        if (basket) next = std::make_shared<const Animation>(with_basket_on_counter(*next));
    }
    // A carry pose ("a2o-plateDinner-carry": the arm holding a plate out)
    // stays on while the Sim holds something.
    if (name.ends_with("-carry") && !next->moves_sim_root()) {
        lay_over(w, next, name, mirrored, true, 2);
    }
    // An animation that leaves the Sim's body alone (eating, chewing: arms
    // and head only) plays over the pose the last one left, from the same
    // place: a seated Sim stays seated.
    if (!next->moves_sim_root() && a.animation) {
        const float length = std::max(a.animation->seconds(), 1e-3f);
        const float tick = static_cast<float>(std::min(a.time, static_cast<double>(length)) / Animation::kSecondsPerTick);
        Animation layered = next->over(*a.animation, tick);
        // (Its spine keyed for an upright Sim: a seated one's root, tipped
        // back, is stood up so it doesn't lean back through the chair.)
        // One made for a seated Sim (a dining chair's "DN", a lounge
        // chair's "LN", "sit") keys its spine from the seated root, as the
        // game plays it: left on it (stood up, it hunched over).
        if (auto sim = m_animated_sims.find(w.model); sim != m_animated_sims.end() && !made_seated(name, sim->second.rig.skeleton, *next)) {
            stand_root_up(sim->second.rig.skeleton, *next, layered);
        }
        a.animation = std::make_shared<const Animation>(std::move(layered));
        a.animation_name = name;
        // It plays left for right as its own script says, whatever the pose
        // under it does: sipping from a cup held in the right hand while
        // sat in a chair got into mirrored (animate_sims).
        a.layer_bones.clear();
        for (const AnimationChannel& c : next->channels) {
            if (next->sim_target(c.target)) a.layer_bones.insert(c.name);
        }
        a.layer_mirrored = mirrored;
        lab_animation_started(w, name, sim_root_world(w), true);
        return;
    }
    // (One played over another keeps the other's side, above: a seated
    // Sim's place is the get-in's.)
    // Where the last animation has left the Sim's body, before this one's side is taken.
    const gfx::Mat4 root_before = sim_root_world(w);
    const bool follows = a.animation != nullptr;
    a.mirrored = mirrored;
    a.layer_bones.clear();
    a.anchor = place_animation(w, *next, name, follows ? &root_before : nullptr); // before the animation changes
    a.animation = std::move(next);
    a.animation_name = name;
    lab_animation_started(w, name, root_before, false);
}

std::optional<SimTransform> NeighborhoodView::object_node(int16_t object, uint32_t node_hash, const gfx::Mat4& anchor, bool mirrored,
    int16_t jig, int jig_slot, std::optional<gfx::Mat4>* jig_world)
{
    const Pickable* p = pickable_of(object);
    std::optional<sg::Transform> rest;
    if (p) {
        std::string error;
        if (const auto model = m_models.load(p->resource + "_cres", error)) {
            if (const auto name = model->node_hashes.find(node_hash); name != model->node_hashes.end()) {
                if (const auto node = model->nodes.find(name->second); node != model->nodes.end()) rest = node->second;
            }
        }
    }
    if (!rest) {
        // The game's IK jig (r_handcontrol1_noxyzoffset's frame in the
        // grasps, 0x6E80A11A in 189 of them, a name in no model): a frame
        // in the animation's own axes at the thing reached for, the hand
        // keyed from it by a small offset (a chess piece in the hand at
        // its "event=0", wherever on the board it stands).
        // It stays where it was when the animation started (jig_world):
        // the piece, once in the hand, moves with it.
        gfx::Mat4 world;
        if (jig_world && *jig_world) {
            world = **jig_world;
        } else {
            const Pickable* at = jig ? pickable_of(jig) : p;
            if (!at) return std::nullopt;
            world = m_lot_world * at->local;
            if (jig && jig_slot >= 0) {
                if (const auto o = m_vm_objects.find(jig); o != m_vm_objects.end()) {
                    if (const auto on = container_slot(o->second, at->resource, static_cast<size_t>(jig_slot))) world = world * *on;
                }
            }
            if (jig_world) *jig_world = world;
        }
        const gfx::Mat4 in_anim = anchor.inverse() * world;
        SimTransform out;
        out.m[0][3] = mirrored ? -in_anim.m[12] : in_anim.m[12];
        out.m[1][3] = in_anim.m[13];
        out.m[2][3] = in_anim.m[14];
        return out;
    }
    // Where the node is now: as the object's own animation has moved it (a
    // hand on the espresso machine's lever goes where the lever has gone),
    // else at rest.
    SimTransform n = SimTransform::from(*rest);
    if (m_selected >= 0) {
        const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | p->offset;
        if (const auto ao = m_animated_objects.find(key); ao != m_animated_objects.end() && ao->second.animation) {
            const AnimatedObject& a = ao->second;
            for (size_t b = 0; b < a.skeleton.bones.size(); ++b) {
                if (crc32_mpeg2(a.skeleton.bones[b].name) != node_hash) continue;
                const double length = std::max(a.animation->seconds(), 1e-3f);
                const double t = a.loop ? std::fmod(a.time, length) : std::min(a.time, length);
                auto posed = pose_skeleton(a.skeleton, *a.animation, static_cast<float>(t / Animation::kSecondsPerTick), Animation::Skeletons::Object);
                if (a.mirrored) mirror_object_pose(a.skeleton, *a.animation, posed);
                // (As it has moved from its rest, onto the node's own rest.)
                if (b < posed.size()) n = posed[b] * a.skeleton.bones[b].world.inverse() * n;
                break;
            }
        }
    }
    // Model space -> lot -> the animation's space.
    gfx::Mat4 in_model;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) in_model.m[c * 4 + r] = n.m[r][c];
    }
    const gfx::Mat4 at = anchor.inverse() * m_lot_world * p->local * in_model;
    SimTransform out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) out.m[r][c] = at.m[c * 4 + r];
    }
    // A mirrored animation's pose is mirrored after it's posed: the node
    // as mirrored, so the hand ends up on it.
    if (mirrored) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                if ((r == 0) != (c == 0)) out.m[r][c] = -out.m[r][c];
            }
        }
    }
    return out;
}

std::optional<std::array<float, 2>> NeighborhoodView::turned_round(const Walker& w, const Animation& animation, bool as_mirrored) const
{
    // A social's are stored a quarter or half turn round too (tickling);
    // those that only start with a step to the side are meant so.
    constexpr float kRight = 1.2f, kBack = 3.0f;
    const float least = w.activity && w.activity->with_sim ? kRight : kBack;
    const auto sim = m_animated_sims.find(w.model);
    if (sim == m_animated_sims.end() || !animation.moves_sim_root()) return std::nullopt;
    RootPlacement start = root_placement(sim->second.rig.skeleton, animation, 0);
    RootPlacement end = root_placement(sim->second.rig.skeleton, animation, static_cast<float>(animation.duration_ticks));
    if (!start.found || std::hypot(start.x, start.y) > 0.05f || std::fabs(start.yaw) < least) return std::nullopt;
    if (as_mirrored) start = mirrored(start), end = mirrored(end);
    return std::array{start.yaw, end.yaw};
}

gfx::Mat4 NeighborhoodView::place_animation(Walker& w, const Animation& next, const std::string& name, const gfx::Mat4* root_before)
{
    Activity& a = *w.activity;
    // A social's pair of animations: both from the same place.
    if (a.shared_anchor) {
        a.placed = true;
        return *a.shared_anchor;
    }
    // A Sim's animations are played from where the game has the Sim: its
    // logical place and heading. Each is made to start from there: a
    // dining chair's get-in from the seat (the script snaps the Sim into
    // it first), its root half a metre out at the routing slot the Sim
    // stands on; the get-out from that routing slot (the script snaps the
    // Sim back to it), its root on the seat.
    settle_heading(w);
    const bool with_object = name.size() > 3 && name[1] == '2' && name[2] == 'o';
    // Steps worked out ahead, and getting up once a script has ended, run
    // no Snap: snap as the scripts do. (A live script snaps the Sim itself,
    // when its animations need it: a dining chair's get-in from beside a
    // chair left out from the table is played from where the Sim stands,
    // and only then is the Sim snapped into the seat.)
    const bool scripted = a.thread && !a.thread->done;
    if (scripted) {
        // as the script has it
    } else if (with_object && name.find("getin") != std::string::npos && !w.seated_in) {
        int16_t into = a.animating;
        if (!into && m_selected >= 0) {
            const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
            if (a.object < pickables.size()) into = static_cast<int16_t>(pickables[a.object].object_id);
        }
        if (into) snap_into(w, into, 0);
    } else if (name.find("getout") != std::string::npos && w.seated_in && w.got_in_from) {
        w.x = (*w.got_in_from)[0];
        w.y = (*w.got_in_from)[1];
        w.yaw = (*w.got_in_from)[2];
        leave_seat(w);
    }
    a.placed = true;
    // One that follows another with no walk between starts where the last
    // left the Sim's body: its first frame's root on the last one's last.
    // (The game's animations of an object are made to run on from each
    // other so: a bed's get-in ends where its sleep loop starts, each
    // repeat of the loop where the next starts, and its get-out starts
    // there too, on the side the Sim got in. Played from the Sim's
    // logical place and heading instead, the sleep loop's heading offset
    // turned the Sim another quarter turn each time it repeated, and the
    // get-out started from whichever side the snap found first.)
    if (auto sim = m_animated_sims.find(w.model); root_before && next.moves_sim_root() && sim != m_animated_sims.end()) {
        RootPlacement start = root_placement(sim->second.rig.skeleton, next, 0);
        if (a.mirrored) start = mirrored(start);
        if (start.found) {
            const gfx::Mat4 root = m_lot_world.inverse() * *root_before;
            const float yaw = std::atan2(-root.m[4], root.m[5]);
            gfx::Mat4 anchor = gfx::Mat4::translation(root.m[12], root.m[13], 0) * gfx::Mat4::rotation_z(yaw) * root_matrix(start).inverse();
            // Where that's as good as where the game has the Sim, or turns it
            // but a few degrees, the game's place and heading are kept: a
            // jump on a sofa ends turned a little to one side and the next,
            // left for right, starts turned to the other, and run on exactly
            // each swung the Sim further out, till it jumped in the air in
            // front of the sofa.
            constexpr float kNear = 0.15f, kTurn = 0.2f;
            const float off = std::remainder(std::atan2(-anchor.m[4], anchor.m[5]) - w.yaw, 6.28318531f);
            if (std::fabs(off) < kTurn) {
                const gfx::Mat4 here = gfx::Mat4::translation(w.x, w.y, 0) * gfx::Mat4::rotation_z(w.yaw) * root_matrix(start);
                if (std::hypot(here.m[12] - root.m[12], here.m[13] - root.m[13]) < kNear) {
                    anchor = gfx::Mat4::translation(w.x, w.y, 0) * gfx::Mat4::rotation_z(w.yaw);
                } else {
                    anchor.m[12] = root.m[12] - (here.m[12] - w.x);
                    anchor.m[13] = root.m[13] - (here.m[13] - w.y);
                    const gfx::Mat4 turn = gfx::Mat4::rotation_z(w.yaw);
                    for (int k : {0, 1, 4, 5}) anchor.m[k] = turn.m[k];
                }
            }
            log::debug("{}: runs on from the last animation: played from ({:.2f}, {:.2f}) facing {:.0f}, not ({:.2f}, {:.2f}) facing {:.0f}", name,
                anchor.m[12], anchor.m[13], std::atan2(-anchor.m[4], anchor.m[5]) * 57.2958f, w.x, w.y, w.yaw * 57.2958f);
            w.x = anchor.m[12];
            w.y = anchor.m[13];
            w.yaw = std::atan2(-anchor.m[4], anchor.m[5]);
        }
    } else if (const auto turned = (with_object || a.with_sim) && !w.seated_in ? turned_round(w, next, a.mirrored) : std::nullopt) {
        // Stored turned right round on the spot (the Sim's half of a shop's
        // freezer, its shelves, a bin): played from the Sim's heading it
        // had its back to the object; Sims tickled each other side by side,
        // facing the same way. It's played facing as the Sim does,
        // and leaves the Sim as its last frame does.
        log::debug("{}: stored turned {:.0f}, turned back", name, (*turned)[0] * 57.2958f);
        w.yaw = std::remainder(w.yaw - (*turned)[0], 6.28318531f);
        w.pending_turn = std::remainder(-(*turned)[1], 6.28318531f);
        return m_lot_world * gfx::Mat4::translation(w.x, w.y, w.z) * gfx::Mat4::rotation_z(w.yaw);
    } else if ((w.seated_in || name.find("poolladder-climbin") != std::string::npos) && next.moves_sim_root()) {
        // (Or into the pool: the climb starts behind the spot in the water,
        // on land, and turns the Sim round.)
        // The first animation played once the Sim is snapped into a seat
        // (a toilet's, a dining chair's get-in from where the Sim stands)
        // is played from the seat turned by its heading offset, so that it
        // ends facing the way the seat does: "getIn-N" starts behind the
        // seat and turns the Sim round to sit. (Played from the seat as it
        // faces, the Sim sat on a toilet backwards.) Afterwards the Sim
        // faces as the seat does again.
        const float offset = a.mirrored ? -next.heading_offset : next.heading_offset;
        if (offset != 0) {
            log::debug("{}: played from the seat turned {:.0f}, by its heading offset", name, offset * 57.2958f);
            w.yaw = std::remainder(w.yaw + offset, 6.28318531f);
        }
    }
    // (Mirrored, it turns the other way.)
    w.pending_turn = a.mirrored ? -next.heading_offset : next.heading_offset;
    const gfx::Mat4 from = m_lot_world * gfx::Mat4::translation(w.x, w.y, w.z) * gfx::Mat4::rotation_z(w.yaw);
    // An animation that starts somewhere else than the Sim is now jumps
    // it there: worth knowing (a Snap the game would have done that we
    // don't, a global slot), so it shows in the log.
    if (auto sim = m_animated_sims.find(w.model); sim != m_animated_sims.end()) {
        RootPlacement start = root_placement(sim->second.rig.skeleton, next, 0);
        if (a.mirrored) start = mirrored(start);
        if (start.found) {
            const gfx::Vec3 at = (m_lot_world.inverse() * from).project({start.x, start.y, 0});
            const gfx::Mat4 now = m_lot_world.inverse() * sim_root_world(w);
            const float jump = std::hypot(at.x - now.m[12], at.y - now.m[13]);
            log::debug("{}{}: played from ({:.2f}, {:.2f}) facing {:.0f}{}; starts {:.2f} from where the Sim is", name,
                a.mirrored ? " (mirrored)" : "", w.x, w.y, w.yaw * 57.2958f, w.seated_in ? ", in its seat" : "", jump);
            if (jump > 0.3f && a.animation) log::info("{}: starts {:.2f} away from where the Sim is", name, jump);
        }
    }
    return from;
}

uint32_t NeighborhoodView::master_guid(uint32_t group, uint16_t part_set) const
{
    const std::pair<uint32_t, uint16_t> key{group, part_set};
    if (const auto it = m_master_guids.find(key); it != m_master_guids.end()) return it->second;
    uint32_t master = 0;
    for (const uint32_t guid : m_definitions.in_group(group)) {
        if (const ObjectDefinition* def = m_definitions.find(guid); def && def->fields[10] == part_set && def->fields[11] == 0xFFFF) master = guid;
    }
    return m_master_guids[key] = master;
}

int NeighborhoodView::part_span(uint32_t group, uint16_t part_set)
{
    const std::pair<uint32_t, uint16_t> key{group, part_set};
    if (m_lone_sets.contains(key)) return 0x7FFF;
    if (const auto it = m_part_spans.find(key); it != m_part_spans.end()) return it->second;
    int parts = 0;
    for (const uint32_t guid : m_definitions.in_group(group)) {
        if (const ObjectDefinition* def = m_definitions.find(guid); def && def->fields[10] == part_set) ++parts;
    }
    return m_part_spans[key] = std::max(parts, 1);
}

const NeighborhoodView::RoomTiles* NeighborhoodView::room_tiles(int level)
{
    if (m_selected < 0) return nullptr;
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    if (m_room_lot != lot.id) {
        m_room_tiles.clear();
        m_room_lot = lot.id;
    }
    auto it = m_room_tiles.find(level);
    if (it == m_room_tiles.end()) {
        RoomTiles r;
        const auto edited = m_edited_arch.find(lot.id);
        std::string error;
        const std::optional<LotArchitecture> loaded = edited == m_edited_arch.end() ? lot_architecture(lot, error) : std::nullopt;
        const LotArchitecture* arch = edited != m_edited_arch.end() ? &edited->second : loaded ? &*loaded : nullptr;
        if (arch) r.rooms = lot_edit::tile_rooms(*arch, level, r.width, r.height);
        it = m_room_tiles.emplace(level, std::move(r)).first;
    }
    return &it->second;
}

std::optional<int16_t> NeighborhoodView::room_at_place(const SimAntics::Place& at)
{
    const RoomTiles* tiles = room_tiles(at.level);
    if (!tiles) return std::nullopt;
    const RoomTiles& r = *tiles;
    const int tx = static_cast<int>(std::floor(at.x)), ty = static_cast<int>(std::floor(at.y));
    if (tx < 0 || ty < 0 || tx >= r.width || ty >= r.height) return std::nullopt;
    const int room = r.rooms[static_cast<size_t>(tx) * static_cast<size_t>(r.height) + static_cast<size_t>(ty)];
    // A pool is a room of its own to the scripts, which is how they tell a
    // Sim in it from one beside it.
    if (m_walk_map.water(at.level, tx, ty)) return kPoolRoom;
    // Outdoors is one room on every level; the rooms of each level apart.
    return static_cast<int16_t>(room > 0 ? room + at.level * 512 : 0);
}

std::optional<std::string> NeighborhoodView::slot_bone(const ObjectDefinition& def, int slot)
{
    const std::tuple<uint32_t, uint32_t, int> key{def.group, static_cast<uint32_t>(def.fields[20]), slot};
    if (const auto it = m_slot_bones.find(key); it != m_slot_bones.end()) return it->second;
    return m_slot_bones.emplace(key, container_slot_bone(m_resources, def, slot)).first->second;
}

std::optional<gfx::Mat4> NeighborhoodView::container_slot(const VmObject& holder, const std::string& resource, size_t k)
{
    const ObjectDefinition* def = m_definitions.find(holder.guid);
    const auto bone = def ? slot_bone(*def, static_cast<int>(k)) : std::nullopt;
    if (!bone) return std::nullopt;
    if (bone->empty()) return gfx::Mat4{};
    std::string error;
    const auto model = m_models.load(resource + "_cres", error);
    if (!model) return std::nullopt;
    const auto node = model->nodes.find(*bone);
    if (node == model->nodes.end()) return std::nullopt;
    const sg::Transform& t = node->second;
    return gfx::Mat4::translation(t.t[0], t.t[1], t.t[2]) * gfx::Mat4::rotation(t.q[0], t.q[1], t.q[2], t.q[3]);
}

std::optional<std::array<float, 2>> NeighborhoodView::slot_place(int16_t object, int slot)
{
    const Pickable* p = pickable_of(object);
    const auto o = m_vm_objects.find(object);
    if (!p || o == m_vm_objects.end()) return std::nullopt;
    const auto on = container_slot(o->second, p->resource, static_cast<size_t>(std::max(slot, 0)));
    const gfx::Mat4 at = on ? p->local * *on : p->local;
    return std::array<float, 2>{at.m[12], at.m[13]};
}

std::optional<gfx::Mat4> NeighborhoodView::posed_container_slot(const VmObject& holder, const Pickable& p, int slot)
{
    const ObjectDefinition* def = m_definitions.find(holder.guid);
    const auto bone = def ? slot_bone(*def, slot) : std::nullopt;
    if (bone && !bone->empty() && m_selected >= 0) {
        const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | p.offset;
        if (const auto a = m_animated_objects.find(key); a != m_animated_objects.end() && a->second.animation) {
            const AnimatedObject& ao = a->second;
            if (const int b = ao.skeleton.find(*bone); b >= 0) {
                const double t = ao.shown();
                // Posed once for all its slots at this moment.
                SlotPose& sp = m_slot_pose;
                if (sp.key != key || sp.animation != ao.animation.get() || sp.time != t || sp.mirrored != ao.mirrored) {
                    sp.world = pose_skeleton(ao.skeleton, *ao.animation, static_cast<float>(t / Animation::kSecondsPerTick), Animation::Skeletons::Object);
                    if (ao.mirrored) mirror_object_pose(ao.skeleton, *ao.animation, sp.world);
                    sp.key = key, sp.animation = ao.animation.get(), sp.time = t, sp.mirrored = ao.mirrored;
                }
                if (static_cast<size_t>(b) < sp.world.size()) {
                    gfx::Mat4 in_model;
                    for (int r = 0; r < 3; ++r) {
                        for (int c = 0; c < 4; ++c) in_model.m[c * 4 + r] = sp.world[static_cast<size_t>(b)].m[r][c];
                    }
                    return in_model;
                }
            }
        }
    }
    return container_slot(holder, p.resource, static_cast<size_t>(slot));
}

std::optional<std::array<float, 3>> NeighborhoodView::slot_seat(int16_t object, int slot)
{
    const Pickable* p = pickable_of(object);
    const auto o = m_vm_objects.find(object);
    if (!p || o == m_vm_objects.end()) return std::nullopt;
    // The slot where the object's model has it now: a chair a get-in left
    // pulled out from the table carries its seat with it (the game keeps a
    // Sim in a slot on the slot's joint as the object is posed).
    const auto on = posed_container_slot(o->second, *p, std::max(slot, 0));
    const gfx::Mat4 at = on ? p->local * *on : p->local;
    return std::array<float, 3>{at.m[12], at.m[13], std::atan2(at.m[1], at.m[0])};
}

bool NeighborhoodView::snap_into(Walker& w, int16_t object, int slot)
{
    settle_heading(w);
    const auto seat = slot_seat(object, slot);
    if (!seat && w.away && m_vm_objects.count(object)) {
        // A driver put at the wheel before the car is shown: seen once the car is.
        w.seated_in = object;
        w.seat_slot = slot;
        return true;
    }
    if (!seat) return false;
    if (!w.seated_in) w.got_in_from = std::array<float, 3>{w.x, w.y, w.yaw};
    if (w.seated_in != object) w.seat_pose = nullptr;
    w.seat_slot = slot;
    const float from_x = w.x, from_y = w.y, from_yaw = w.yaw;
    w.seated_in = object;
    // Into the slot, facing as it does: a Sim sits square in its chair
    // whichever side it came in from.
    log::debug("Snapped into {} (slot {}) at ({:.2f}, {:.2f}), facing {:.0f} (was {:.0f})", object, slot, (*seat)[0], (*seat)[1], (*seat)[2] * 57.2958f, w.yaw * 57.2958f);
    w.x = (*seat)[0];
    w.y = (*seat)[1];
    w.yaw = (*seat)[2];
    lab_snapped(w, object, slot, from_x, from_y, from_yaw);
    return true;
}

void NeighborhoodView::leave_seat(Walker& w)
{
    // For the scripts too: one still held by the chair it had got up from was
    // sent back to it to get up again when the next script stood it up (a
    // Sim setting off for its taxi).
    if (w.seated_in) {
        // A seat isn't in use once its Sim is up. Left so, no one could sit on
        // a sofa or a chair again after its Sim was told to do something else.
        m_vm.got_up(static_cast<int16_t>(w.object_id), w.seated_in);
        m_vm.contain(static_cast<int16_t>(w.object_id), 0, -1);
    }
    w.seated_in = 0;
    w.got_in_from.reset();
}

void NeighborhoodView::ride_along(double dt)
{
    for (Walker& w : m_walkers) {
        if (!w.seated_in) w.seat_pose = nullptr;
        if (!w.seat_pose) continue;
        // (Still getting in: the get-in is played from beside the door.)
        const Activity* a = w.activity ? &*w.activity : nullptr;
        if (a && a->animation && a->time < a->animation->seconds()) continue;
        const auto seat = slot_seat(w.seated_in, w.seat_slot);
        const Pickable* vehicle = pickable_of(w.seated_in);
        if (w.away == (seat && vehicle)) {
            w.away = !w.away;
            if (!w.away && vehicle) w.level = m_walk_map.level_at(vehicle->local.m[12], vehicle->local.m[13], vehicle->local.m[14]);
            show_walkers();
        }
        if (w.away) continue;
        w.x = (*seat)[0];
        w.y = (*seat)[1];
        // Facing as the seat does. A passenger's pose is made turned from the
        // way it got in by, facing the car's side; the driver's isn't.
        w.yaw = std::remainder((*seat)[2] - w.seat_turn, 6.28318531f);
        w.z = vehicle->local.m[14];
        place_walker(w);
        const double before = w.seat_time;
        w.seat_time += dt;
        if (w.instance < m_instances.size()) play_events(*w.seat_pose, before, w.seat_time, m_instances[w.instance].world, w.instance);
    }
}

void NeighborhoodView::settle_heading(Walker& w)
{
    if (w.pending_turn == 0) return;
    // (The animations' heading offsets turn the other way from our yaw.)
    w.yaw = std::remainder(w.yaw - w.pending_turn, 6.28318531f);
    w.pending_turn = 0;
}

bool NeighborhoodView::stops_routing(const Walker& w) const
{
    if (!w.activity || !w.activity->thread || !w.activity->thread->interrupted) return false;
    constexpr size_t kNonInterruptible = 71;
    const auto o = m_vm_objects.find(w.object_id);
    return o == m_vm_objects.end() || o->second.person_data.size() <= kNonInterruptible || o->second.person_data[kNonInterruptible] == 0;
}

void NeighborhoodView::end_activity(Walker& w)
{
    if (!w.activity) return;
    const Activity a = std::move(*w.activity);
    w.activity.reset();
    w.action.clear();
    // A stool a child stood on goes when it is through: the fridge's is left
    // standing there after a drink (the animation shows it twice and never
    // takes it away).
    constexpr uint32_t kStepStool = 0x22555949;
    std::vector<int16_t> stools;
    for (const int16_t id : m_script_objects) {
        const auto o = m_vm_objects.find(id);
        const Pickable* p = o != m_vm_objects.end() && o->second.guid == kStepStool ? pickable_of(id) : nullptr;
        if (p && std::hypot(p->local.m[12] - w.x, p->local.m[13] - w.y) < 1.0f) stools.push_back(id);
    }
    for (const int16_t id : stools) m_vm.take_away(id);
    // What it held goes on being held; how it sat or wrote doesn't.
    std::erase_if(w.overlays, [](const Walker::Overlay& o) { return !o.carry; });
    // Interactions leave the "non-interruptible" mark cleared, as the game does,
    // and the object they were on ("ci: Current Interaction Object ID", 80):
    // a pastry baking in the oven asks whether anyone is busy with it, and
    // took the Sim that had walked off as still there, so nobody was sent
    // to take it out and it burned.
    if (const auto o = m_vm_objects.find(w.object_id); o != m_vm_objects.end() && o->second.person_data.size() > 80) {
        o->second.person_data[71] = 0;
        o->second.person_data[80] = 0;
    }
    if (m_selected >= 0) {
        // The object stays as its last animation left it (a chair pushed
        // back in by its get-out), unless it was stopped halfway.
        const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
        const auto& pickables = m_lot_pickables[lot];
        if (a.object < pickables.size()) {
            const auto it = m_animated_objects.find(static_cast<uint64_t>(static_cast<uint32_t>(lot)) << 32 | pickables[a.object].offset);
            const bool finished = it != m_animated_objects.end() && it->second.animation && !it->second.loop &&
                it->second.time >= it->second.animation->seconds();
            if (!finished) reset_object_pose(pickables[a.object].offset);
        }
    }
    // Stay where the last animation left the Sim (standing up from a chair
    // ends in front of it) if that's near where it stood; else go back there.
    if (a.animation) {
        w.activity = a; // for its pose
        const gfx::Mat4 at = m_lot_world.inverse() * sim_root_world(w);
        w.activity.reset();
        const float x = at.m[12], y = at.m[13];
        const bool inside = x >= 0 && y >= 0 && x < static_cast<float>(m_walk_map.width()) && y < static_cast<float>(m_walk_map.height());
        log::debug("{}: its last animation leaves the Sim at ({:.2f}, {:.2f}), {:.2f} from where it stood{}", a.name, x, y,
            std::hypot(x - w.x, y - w.y), inside && m_walk_map.walkable(w.level, static_cast<int>(x), static_cast<int>(y)) ? "" : " (not walkable)");
        // (Standing up from a chair can end just inside the chair's own
        // tile, which isn't walkable; paths start from there all the same.)
        const float moved = std::hypot(x - w.x, y - w.y);
        // Out of any seat it was snapped into, as far as the scripts know too.
        leave_seat(w);
        w.pending_turn = 0;
        if (inside && (moved < 1.5f || (moved < 6.0f && m_walk_map.walkable(w.level, static_cast<int>(x), static_cast<int>(y))))) {
            w.x = x;
            w.y = y;
            w.yaw = std::atan2(-at.m[4], at.m[5]);
        }
    } else {
        // (Its last step over already: the turn that one ends with. Two that
        // had tickled each other stood a quarter turn away from each other.)
        settle_heading(w);
    }
    place_walker(w);
    // Then what was asked while it wound down.
    if (w.queued) {
        const Walker::Queued next = std::move(*w.queued);
        w.queued.reset();
        start_queued(w, next);
    }
}

void NeighborhoodView::advance_activities(double dt, double game_hours)
{
    // Lockouts wear off as the game ticks (30 a second).
    m_lockout_ticks += dt * 30.0;
    if (const int ticks = static_cast<int>(m_lockout_ticks); ticks > 0) {
        m_lockout_ticks -= ticks;
        SimAntics::count_down_lockouts(m_vm_objects, ticks);
        SimAntics::count_person_ticks(m_vm_objects, ticks);
        // Objects' main scripts, for the objects scripts have made.
        if ((!m_vm.object_threads.empty() || !m_vm.pending_mains.empty()) && m_selected >= 0) {
            m_vm.run_object_threads(ticks, [&](int16_t owner, const SimAntics::PlanStep& st) {
                if (st.object_animation.empty()) return;
                update_script_graphics();
                const Pickable* p = pickable_of(st.object ? st.object : owner);
                if (p) play_object_animation(p->offset, p->resource, st.object_animation, false, st.mirrored, st.backwards);
            });
        }
        // Objects' timers (On Timer): the trees they asked for, on time.
        if (!m_vm.timers.empty() && m_selected >= 0) {
            const int32_t lot = m_lots[static_cast<size_t>(m_selected)].id;
            m_vm.run_timers(ticks, [&](int16_t owner, const SimAntics::PlanStep& st) {
                if (st.object_animation.empty()) return;
                update_script_graphics();
                const Pickable* p = pickable_of(st.object ? st.object : owner);
                if (p) play_object_animation(p->offset, p->resource, st.object_animation, false, st.mirrored, st.backwards);
                (void)lot;
            });
        }
    }
    for (Walker& w : m_walkers) {
        // Needs move as interactions set them changing.
        if (auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id)); o != m_vm_objects.end() && o->second.motives_known) {
            SimAntics::advance_motives(o->second, game_hours);
            w.motives = o->second.motives;
            w.motives_known = true;
        }
        if (!w.activity) continue;
        Activity& a = *w.activity;
        if (a.thread) {
            a.elapsed += dt;
            if (a.routing) a.arrived = a.elapsed;
            SimAntics::Thread& t = *a.thread;
            if (t.done) {
                // Seated after the script ended; or getting up, then on to what's next.
                // A meal over, the Sim gets up from the table after a moment,
                // as the game's Sims do, rather than holding the last bite's
                // pose until told to do something else. So it does from the
                // chair it used something else in, a computer: it sat there
                // with its hands off the keys for good.
                const auto from_chair = [&] {
                    const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
                    return w.seated_in && a.object < pickables.size() && pickables[a.object].object_id != static_cast<uint16_t>(w.seated_in);
                };
                if (!a.getting_out && a.holding && a.seated && (a.name == "Eat" || from_chair()) && !w.queued && w.later.empty()) {
                    constexpr double kLingerSeconds = 2.0;
                    a.after_end += dt;
                    if (a.after_end >= kLingerSeconds) get_up(w);
                    continue;
                }
                // Something a script queued meanwhile (off to the taxi that has
                // come) has it get up too.
                if (!a.getting_out && a.holding && w.queued && !get_up(w)) {
                    end_activity(w);
                    continue;
                }
                if (!a.getting_out || !a.animation) continue;
                const double before = a.time;
                a.time += dt;
                const double length = a.animation->seconds();
                play_events(*a.animation, before, std::min(a.time, length + 1e-3), m_instances[w.instance].world, w.instance);
                if (a.time >= length) end_activity(w);
                continue;
            }
            // Sitting goes on until there's something else to do: the taxi
            // honked for ever at a Sim in an armchair.
            if (a.name == "Sit" && w.queued && !t.interrupted) t.interrupted = true;
            // A script that hasn't shown anything after a while (waiting
            // on something not done yet): fall back on working it out ahead.
            // Not while another Sim is busy with the same object, or about
            // to be: it waits on them (a shopper at the register while the
            // clerk rings up).
            const auto partnered = [&] {
                for (const Walker& o : m_walkers) {
                    if (&o == &w) continue;
                    if (o.activity && o.activity->object == a.object) return true;
                    if (o.pending_tree && o.pending_object == a.object) return true;
                    if (o.queued && !o.queued->walk && o.queued->object == a.object) return true;
                    for (const Walker::Queued& q : o.later) {
                        if (!q.walk && q.object == a.object) return true;
                    }
                }
                return false;
            };
            // One that dances does it all with overlays.
            const bool laid_over = std::any_of(w.overlays.begin(), w.overlays.end(), [](const Walker::Overlay& o) { return o.whole_body; });
            if (!t.done && t.animations == 0 && !laid_over && a.elapsed - a.arrived > 3.0 && !t.interrupted && !a.routing && a.object != SIZE_MAX && !partnered()) {
                log::info("{}: its script shows nothing yet; working it out ahead instead", a.name);
                const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
                if (a.object < pickables.size()) {
                    Activity fresh;
                    fresh.object = a.object;
                    fresh.instance = a.instance;
                    fresh.name = a.name;
                    fresh.tree = a.tree;
                    const Pickable p = pickables[a.object];
                    if (start_planned_activity(w, p, fresh.tree, std::move(fresh))) continue;
                }
                end_activity(w);
                continue;
            }
            // A safety net for a script that never winds down; not while
            // its script says it's busy putting things away.
            if (stops_routing(w) && (a.since_interrupted += dt) > 20.0) {
                log::info("{}: didn't wind down; stopped", a.name);
                end_activity(w);
                continue;
            }
            if (a.routing && a.standing_to_route) {
                // Getting up before walking to a slot.
                if (a.animation) {
                    const double before = a.time;
                    a.time += dt;
                    const double length = a.animation->seconds();
                    play_events(*a.animation, before, std::min(a.time, length + 1e-3), m_instances[w.instance].world, w.instance);
                    if (a.time < length) continue;
                    a.time = length;
                }
                a.standing_to_route = false;
                a.seated.reset();
                a.no_route = false;
                if (a.animation) {
                    // Up: the Sim stands where the get-up left it, and walks
                    // (or finds it's there) from its feet. Left in the
                    // get-up's pose, it counted as there by distance alone
                    // and put a book away from beside the armchair.
                    const gfx::Mat4 at = m_lot_world.inverse() * sim_root_world(w);
                    w.x = at.m[12];
                    w.y = at.m[13];
                    w.yaw = std::atan2(-at.m[4], at.m[5]);
                    w.pending_turn = 0;
                    leave_seat(w);
                    a.animation = nullptr;
                    a.time = 0;
                    place_walker(w);
                }
                const bool stopped = stops_routing(w);
                a.routing = !stopped && route_to_slot(w, t.wait);
                if (a.routing) continue;
                m_vm.finish_wait(t, !stopped && !a.no_route);
                follow_script(w);
                continue;
            }
            if (a.routing) {
                // Walking to a slot; asked to stop on the way, it stops there.
                const bool stop = stops_routing(w) && (w.walking() || w.face);
                if (stop) {
                    w.path.clear();
                    w.next = 0;
                    w.face = false;
                }
                if (!stop && (w.walking() || w.face)) continue;
                a.routing = false;
                m_vm.finish_wait(t, !stop);
                follow_script(w);
                continue;
            }
            if (a.animation_wait && a.animation) {
                const double before = a.time;
                a.time += dt;
                const double length = a.animation->seconds();
                play_events(*a.animation, before, std::min(a.time, length + 1e-3), m_instances[w.instance].world, w.instance);
                run_script_events(w, *a.animation, before, std::min(a.time, length + 1e-3));
                if (!w.activity || !w.activity->thread) continue;
                if (a.time < length) continue;
                a.time = length; // hold the last pose while the script goes on
                a.animation_wait = false;
                m_vm.finish_wait(t, true);
                follow_script(w);
                continue;
            }
            if (t.wait.kind == SimAntics::WaitKind::Food || t.wait.kind == SimAntics::WaitKind::Question) continue; // until the player answers
            if (a.wait_left > 0) {
                a.wait_left -= dt;
                if (a.wait_left > 0) continue;
            }
            if (dt <= 0) continue; // paused
            m_vm.finish_wait(t, true);
            follow_script(w);
            continue;
        }
        if (!a.animation) {
            begin_step(w);
            continue;
        }
        const double before = a.time;
        a.time += dt;
        const double length = a.animation->seconds();
        if (a.looping && a.time >= length && length > 0) play_events(*a.animation, before, std::fmod(a.time, length), m_instances[w.instance].world, w.instance);
        else play_events(*a.animation, before, std::min(a.time, length + 1e-3), m_instances[w.instance].world, w.instance);
        if (a.time < length) continue;
        if (a.looping) {
            a.time = length > 0 ? std::fmod(a.time, length) : 0;
            continue;
        }
        // The last step of a plan that was cut off: stay in its last pose
        // (sitting, lying down) until told to do something else.
        if ((!a.plan.complete || a.holding) && a.step + 1 >= a.plan.steps.size()) {
            a.time = length;
            continue;
        }
        // Two at something together take each step together (a child's trade
        // of places in Punch U is a little shorter than its parent's).
        if (a.with_sim && a.step + 1 < a.plan.steps.size()) {
            const Walker* o = walker_by_id(a.with_sim);
            const Activity* theirs = o && o->activity && o->activity->with_sim == w.object_id && o->activity->animation ? &*o->activity : nullptr;
            if (theirs && (theirs->step < a.step || (theirs->step == a.step && theirs->time < theirs->animation->seconds()))) {
                a.time = length;
                continue;
            }
        }
        ++a.step;
        begin_step(w);
    }
}

const std::string& NeighborhoodView::skeleton_name(const std::string& resource)
{
    auto it = m_skeleton_names.find(resource);
    if (it != m_skeleton_names.end()) return it->second;
    std::string name, error;
    if (auto d = m_resources.read(key_from_name(resource + "_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error)) {
        if (auto c = sg::Collection::parse(*d, error)) {
            const SimSkeleton skeleton = SimSkeleton::from(*c);
            if (!skeleton.bones.empty()) name = skeleton.bones.front().name;
        }
    }
    return m_skeleton_names.emplace(resource, std::move(name)).first->second;
}

const NeighborhoodView::Pickable* NeighborhoodView::animated_object(const Pickable* named, const std::string& name, const Walker& w)
{
    const auto anim = animation(name + "_anim");
    if (!anim || anim->targets.empty()) return named;
    auto moves = [&](const Pickable* p) { return p && anim->target_named(skeleton_name(p->resource)) >= 0; };
    if (moves(named)) return named;
    for (const auto& [id, holder] : m_script_held) {
        if (holder != static_cast<int16_t>(w.object_id)) continue;
        if (const Pickable* held = pickable_of(id); moves(held)) return held;
    }
    return named;
}

std::vector<MenuEntry> NeighborhoodView::menu_of(const Pickable& p, char age)
{
    auto o = m_vm_objects.find(static_cast<int16_t>(p.object_id));
    if (!p.object_id || o == m_vm_objects.end()) return m_interactions.entries(p.resource, age);
    const VmObject* kind = &o->second;
    // A part of something bigger, without a table of its own: the one its
    // whole has.
    constexpr size_t kField = ObjectInteractions::kTableField, kMasterId = 10, kPart = 11;
    uint16_t id = kind->definition[kField];
    if ((id == 0 || id == 0xFFFF) && kind->definition[kMasterId] != 0) {
        for (const uint32_t guid : m_definitions.in_group(kind->private_group)) {
            const ObjectDefinition* d = m_definitions.find(guid);
            if (d && d->fields[kMasterId] == kind->definition[kMasterId] && d->fields[kPart] == 0xFFFF) id = d->fields[kField];
        }
    }
    return m_interactions.entries(kind->private_group, kind->semi_group, id, age);
}

bool NeighborhoodView::play_object_animation(size_t offset, const std::string& resource, const std::string& name, bool loop, bool mirrored, bool backwards)
{
    const bool played = start_object_animation(offset, resource, name, loop, mirrored, backwards);
    lab_object_animation(offset, resource, name, played, loop, mirrored);
    return played;
}

bool NeighborhoodView::start_object_animation(size_t offset, const std::string& resource, const std::string& name, bool loop, bool mirrored, bool backwards)
{
    if (m_selected < 0) return false;
    const size_t instance = m_lot_contents_start + offset;
    if (instance >= m_instances.size()) return false;
    auto anim = animation(name + "_anim");
    if (!anim) return false;
    const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | offset;
    auto it = m_animated_objects.find(key);
    if (it == m_animated_objects.end()) {
        // First time: the object's skeleton and its own copy of the model.
        std::string error;
        auto model = m_models.load(resource + "_cres", error);
        if (!model) return false;
        AnimatedObject a;
        if (auto d = m_resources.read(key_from_name(resource + "_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error)) {
            if (auto c = sg::Collection::parse(*d, error)) a.skeleton = SimSkeleton::from(*c);
        }
        const bool movable = std::any_of(model->meshes.begin(), model->meshes.end(), [](const ModelMesh& m) { return !m.joints.empty() || !m.morphs.empty(); });
        if (a.skeleton.bones.empty() || !movable) {
            log::debug("{} has no moving parts for {}", resource, name);
            a.model = -1;
            it = m_animated_objects.emplace(key, std::move(a)).first;
        } else {
            // Made as the copy it showed was: without its wall shadows
            // where no wall stands (else they'd show as dark panes beside
            // it), in the materials it wears (a white chess piece in the hand).
            const auto recipe = m_variant_recipes.find(m_instances[instance].model);
            a.rest = recipe != m_variant_recipes.end() ? made_model(*model, recipe->second) : *model;
            a.posed = a.rest;
            a.model = m_model_renderer.add(a.posed);
            note_bounds(a.model, a.posed);
            note_glows(a.model, a.posed);
            it = m_animated_objects.emplace(key, std::move(a)).first;
        }
    }
    AnimatedObject& a = it->second;
    if (a.model < 0) return false;
    // Posed by the animation now, not as the lot saved it.
    {
        auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
        const auto p = std::find_if(pickables.begin(), pickables.end(), [&](const Pickable& q) { return q.offset == offset && q.object_id; });
        if (p != pickables.end() && p->as_saved) {
            m_instances[instance].world = m_instances[instance].world * p->saved_pose.inverse();
            p->as_saved = false;
        }
    }
    m_instances[instance].model = a.model;
    // A still that only sets the shape ("o-foodPrepCereal-full": how full the
    // bowl is) leaves what's playing to play on: the milk goes on being poured.
    if (!loop && a.animation && !a.settled && a.animation->duration_ticks > 1 && anim->duration_ticks <= 1 && anim->only_shapes()) {
        hold_shape(a);
        for (size_t m = 0; m < a.rest.meshes.size(); ++m) a.shape[m] = object_morph_weights(a.rest.meshes[m], *anim, 0, a.shape[m]);
        return true;
    }
    hold_shape(a);
    a.animation = anim;
    a.played = a.overlay ? std::make_shared<const Animation>(anim->topped_by(*a.overlay)) : anim;
    a.time = 0;
    a.loop = loop;
    a.mirrored = mirrored;
    a.backwards = backwards;
    a.name = name;
    a.settled = false;
    return true;
}

void NeighborhoodView::overlay_script_object(int16_t id, const std::string& name)
{
    if (m_selected < 0) return;
    const auto it = m_script_pickables.find(id);
    const auto& pickables = m_lot_pickables[m_script_lot];
    if (it == m_script_pickables.end() || it->second >= pickables.size()) return;
    const Pickable& p = pickables[it->second];
    const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | p.offset;
    auto anim = name.empty() ? nullptr : animation(name + "_anim");
    auto found = m_animated_objects.find(key);
    if (anim && (found == m_animated_objects.end() || !found->second.animation)) {
        // Nothing playing yet: the overlay is the pose.
        if (!play_object_animation(p.offset, p.resource, name, false, false)) return;
        found = m_animated_objects.find(key);
    }
    if (found == m_animated_objects.end() || found->second.model < 0) return;
    AnimatedObject& a = found->second;
    a.overlay = anim;
    if (a.animation) a.played = anim ? std::make_shared<const Animation>(a.animation->topped_by(*anim)) : a.animation;
    a.settled = false;
}

void NeighborhoodView::hold_shape(AnimatedObject& a)
{
    if (!a.animation) return;
    const Animation& played = a.played ? *a.played : *a.animation;
    const double t = a.shown();
    a.shape.resize(a.rest.meshes.size());
    for (size_t m = 0; m < a.rest.meshes.size(); ++m) {
        a.shape[m] = object_morph_weights(a.rest.meshes[m], played, static_cast<float>(t / Animation::kSecondsPerTick), a.shape[m]);
    }
}

void NeighborhoodView::reset_object_pose(size_t offset, bool keep_shape)
{
    if (m_selected < 0) return;
    const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | offset;
    auto it = m_animated_objects.find(key);
    if (it == m_animated_objects.end() || it->second.model < 0) return;
    AnimatedObject& a = it->second;
    if (keep_shape) hold_shape(a);
    else a.shape.clear();
    a.animation = nullptr;
    a.overlay = a.played = nullptr;
    a.settled = true;
    for (size_t m = 0; m < a.rest.meshes.size(); ++m) {
        if (a.rest.meshes[m].joints.empty() && a.rest.meshes[m].morphs.empty()) continue;
        if (keep_shape && m < a.shape.size()) pose_object_mesh(a.rest.meshes[m], {}, a.posed.meshes[m], a.shape[m]);
        else a.posed.meshes[m].vertices = a.rest.meshes[m].vertices;
        m_model_renderer.update_vertices(a.model, m, a.posed.meshes[m].vertices);
    }
}

void NeighborhoodView::animate_objects(double dt)
{
    if (m_selected < 0) return;
    const uint32_t lot = static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id);
    std::vector<size_t> ended; // the objects (their places in the lot's contents) whose animations ran out
    for (auto& [key, a] : m_animated_objects) {
        if (static_cast<uint32_t>(key >> 32) != lot || a.settled || !a.animation || a.model < 0) continue;
        const double before = a.time;
        a.time += dt;
        const double length = std::max(a.animation->seconds(), 1e-3f);
        const size_t instance = m_lot_contents_start + static_cast<size_t>(key & 0xFFFFFFFFu);
        if (instance < m_instances.size() && !a.backwards) {
            if (a.loop) play_events(*a.animation, std::fmod(before, length), std::fmod(a.time, length), m_instances[instance].world, instance);
            else play_events(*a.animation, before, std::min(a.time, length + 1e-3), m_instances[instance].world, instance);
        }
        if (!a.loop && a.time >= length) {
            a.settled = true; // hold the last pose (an open door stays open)
            ended.push_back(static_cast<size_t>(key & 0xFFFFFFFFu));
        }
        const Animation& played = a.played ? *a.played : *a.animation;
        const float tick = static_cast<float>(a.shown() / Animation::kSecondsPerTick);
        const auto deltas = object_joint_deltas(a.skeleton, played, tick, a.mirrored);
        for (size_t m = 0; m < a.rest.meshes.size() && m < a.posed.meshes.size(); ++m) {
            const ModelMesh& rest = a.rest.meshes[m];
            if (rest.joints.empty() && rest.morphs.empty()) continue;
            // Its blend shapes too (a sink's water spreading as it fills).
            pose_object_mesh(rest, deltas, a.posed.meshes[m], object_morph_weights(rest, played, tick, m < a.shape.size() ? a.shape[m] : std::vector<float>()));
            m_model_renderer.update_vertices(a.model, m, a.posed.meshes[m].vertices);
        }
    }
    follow_sounds();
    // Their events scripts hear they ended, and what those start plays.
    if (ended.empty() || m_vm.object_events.empty()) return;
    const auto& pickables = m_lot_pickables[static_cast<int32_t>(lot)];
    for (size_t offset : ended) {
        for (const Pickable& p : pickables) {
            if (p.offset != offset || !p.object_id) continue;
            for (const SimAntics::PlanStep& st : m_vm.object_animation_ended(static_cast<int16_t>(p.object_id))) {
                if (st.object_animation.empty()) continue;
                const Pickable* q = pickable_of(st.object ? st.object : static_cast<int16_t>(p.object_id));
                if (q) play_object_animation(q->offset, q->resource, st.object_animation, false, st.mirrored, st.backwards);
            }
            break;
        }
    }
}

bool NeighborhoodView::is_archway(const std::string& resource)
{
    if (!m_archway_models) {
        m_archway_models = load_archway_models(m_resources);
        log::info("Catalog: {} archway models", m_archway_models->size());
    }
    const std::string lower = lowercase(resource);
    return m_archway_models->contains(lower) || lower.find("archway") != std::string::npos;
}

void NeighborhoodView::update_doors()
{
    if (m_selected < 0) return;
    auto doors = m_lot_doors.find(m_lots[static_cast<size_t>(m_selected)].id);
    if (doors == m_lot_doors.end()) return;
    for (Door& d : doors->second) {
        if (is_archway(d.resource)) continue; // nothing to open, nothing to hear
        const std::string lower = lowercase(d.resource);
        const bool sliding = lower.find("sliding") != std::string::npos;
        const bool diagonal = lower.find("diagonal") != std::string::npos;
        // The doorway's middle: two-tile doors reach a tile along their +x (a
        // diagonal one's model stands an eighth of a turn from there).
        const float yaw = d.yaw + (diagonal ? 0.7853982f : 0.0f), half = !d.two_tile ? 0.0f : diagonal ? 0.7071068f : 0.5f;
        const float c = std::cos(yaw), s = std::sin(yaw);
        const float mx = d.x + half * c, my = d.y + half * s;
        const Walker* near = nullptr;
        for (const Walker& w : m_walkers) {
            // (Walking for a script counts: a Sim off to its taxi went through
            // shut doors.)
            if (std::abs(w.z - d.z) > 1.5f || (w.activity && !w.walking())) continue;
            if (std::hypot(w.x - mx, w.y - my) < (d.open ? 1.4f : 1.0f) && (w.walking() || d.open)) near = &w;
        }
        if (near && !d.open) {
            // Swing away from the Sim: which side of the wall it comes from.
            const float side = (near->x - mx) * s - (near->y - my) * c;
            d.open = side > 0 ? 1 : -1;
            const std::string anim = sliding ? (diagonal ? "o-slidingDoorDiagonalOpen" : "o-slidingDoorOpen")
                                             : (d.open > 0 ? "o-door-open-CW" : "o-door-open-CCW");
            if (!play_object_animation(d.offset, d.resource, anim)) d.open = 2; // can't move: don't try every frame
            log::debug("{} at ({:.1f}, {:.1f}) opens{}", d.resource, d.x, d.y, d.open == 2 ? " (no moving parts)" : "");
        } else if (!near && d.open && d.open != 2) {
            const std::string anim = sliding ? (diagonal ? "o-slidingdoorDiagonalClose" : "o-slidingDoorClose")
                                             : (d.open > 0 ? "o-door-close-CCW" : "o-door-close-CW");
            play_object_animation(d.offset, d.resource, anim);
            d.open = 0;
        } else if (!near && d.open == 2) {
            d.open = 0;
        }
    }
}

bool NeighborhoodView::heard_at(const gfx::Mat4& where, float& volume, float& pan) const
{
    // Heard louder near the middle of the view, panned left or right of it.
    const gfx::Vec3 p = mirror({where.m[12], where.m[13], where.m[14]});
    const gfx::Vec3 d = p - m_camera.target;
    const float right = d.x * std::cos(m_camera.yaw) - d.z * std::sin(m_camera.yaw);
    const float spread = std::max(m_camera.distance, 5.0f);
    const float far = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) / spread;
    volume = std::clamp(1.1f - 0.5f * far, 0.0f, 1.0f) * std::clamp(25.0f / spread, 0.15f, 1.0f);
    pan = std::clamp(right / spread, -0.8f, 0.8f);
    return volume > 0.02f;
}

void NeighborhoodView::load_broadcasts(const std::filesystem::path& res)
{
    m_broadcasts.load(res);
    m_models.set_live_materials(m_broadcasts.names());
    Broadcasts::Out out;
    out.picture = [this](const std::string& channel, const std::vector<uint8_t>& rgba, int w, int h) {
        m_model_renderer.set_texture_pixels(std::string(ModelLibrary::kLivePicture) + channel, rgba, w, h);
    };
    // Heard from the screen, like the sounds scripts play on objects.
    const auto key = [](int16_t screen) { return std::format("{}:broadcast", screen); };
    out.sound = [this, key](int16_t screen, std::shared_ptr<const PcmSound> sound, double from) {
        if (!m_script_sounds.play_sound) return 0;
        float volume = 1, pan = 0;
        if (const auto instance = instance_of(screen); instance && !heard_at(m_instances[*instance].world, volume, pan)) volume = kFaintest;
        const int voice = m_script_sounds.play_sound(std::move(sound), from, volume, pan);
        if (voice) m_script_voices[key(screen)] = voice;
        return voice;
    };
    out.stop_sound = [this, key](int16_t screen, int voice) {
        if (m_script_sounds.stop) m_script_sounds.stop(voice);
        m_script_voices.erase(key(screen));
    };
    // Scripts wait for a video game's movie by this attribute of the screen:
    // 1 while it plays, 2 once it's over.
    out.state = [this](int16_t screen, bool ended) {
        constexpr size_t kMovieState = 11;
        const auto o = m_vm_objects.find(screen);
        if (o != m_vm_objects.end() && o->second.attributes.size() > kMovieState) o->second.attributes[kMovieState] = ended ? 2 : 1;
    };
    m_broadcasts.set_out(std::move(out));
}

void NeighborhoodView::script_sound(int16_t object, bool start, const std::string& name, int16_t by)
{
    // The Sim it goes by, for its voice or skill: the one it plays on, or
    // whose script plays it on an object (a piano).
    const auto on = m_vm_objects.find(object);
    const int16_t sim = by && (on == m_vm_objects.end() || !on->second.person) ? by : object;
    if (!m_script_sounds.play) return;
    const std::string key = std::format("{}:{}", object, lowercase(name));
    auto it = m_script_voices.find(key);
    if (!start) {
        // Stopped by name: the one this object started, else any playing it.
        if (it == m_script_voices.end()) {
            it = std::find_if(m_script_voices.begin(), m_script_voices.end(),
                [&](const auto& v) { return v.first.ends_with(":" + lowercase(name)); });
        }
        if (it == m_script_voices.end()) return;
        m_script_sounds.stop(it->second);
        log::debug("Sound {} stops", name);
        m_script_voices.erase(it);
        return;
    }
    // Still playing: scripts ask again each time round their loop.
    if (it != m_script_voices.end() && m_script_sounds.playing(it->second)) return;
    // The object's own animation may have the same loop going (a taxi's
    // engine as it drives): the script's takes over from it.
    if (auto own = m_loop_voices.find(key); own != m_loop_voices.end()) {
        m_script_sounds.stop(own->second.voice);
        m_loop_voices.erase(own);
    }
    // Where it plays: the Sim's or object's place on the lot.
    float volume = 1, pan = 0;
    if (const auto instance = instance_of(object); instance && !heard_at(m_instances[*instance].world, volume, pan)) volume = kFaintest;
    // A loop ("_lp") plays on until a script stops it.
    const int voice = m_script_sounds.play(voiced(name, static_cast<uint16_t>(sim)), volume, pan, lowercase(name).ends_with("_lp"),
        skill_level_at_object(sim));
    log::debug("Sound {} plays (voice {})", name, voice);
    if (voice) m_script_voices[key] = voice;
    else m_script_voices.erase(key);
}

std::optional<size_t> NeighborhoodView::instance_of(int16_t object)
{
    for (const Walker& w : m_walkers) {
        if (w.object_id == static_cast<uint16_t>(object) && w.instance < m_instances.size()) return w.instance;
    }
    if (const Pickable* p = pickable_of(object); p && m_lot_contents_start + p->offset < m_instances.size()) return m_lot_contents_start + p->offset;
    return std::nullopt;
}

void NeighborhoodView::follow_sounds()
{
    if (!m_script_sounds.stop || !m_script_sounds.move) return;
    // An object's loop is over with the animation that started it.
    for (auto it = m_loop_voices.begin(); it != m_loop_voices.end();) {
        const uint64_t key = static_cast<uint64_t>(static_cast<uint32_t>(m_lots[static_cast<size_t>(m_selected)].id)) << 32 | it->second.offset;
        const auto a = m_animated_objects.find(key);
        const bool on = a != m_animated_objects.end() && a->second.animation && !a->second.settled &&
            std::ranges::any_of(a->second.animation->events, [&](const AnimationEvent& e) { return it->first.ends_with(":" + lowercase(e.sound())); });
        if (on) {
            ++it;
            continue;
        }
        m_script_sounds.stop(it->second.voice);
        it = m_loop_voices.erase(it);
    }
    // Each is heard from where its object or Sim is now: a taxi pulls up
    // and drives off, the camera turns away.
    const auto follow = [&](const std::string& key, int voice) {
        const auto instance = instance_of(static_cast<int16_t>(std::atoi(key.c_str())));
        if (!instance) {
            // Taken off the lot since (a taxi once it has driven off, whose
            // scripts leave its engine running): silent till it's back.
            if (m_placed_voices.contains(voice)) m_script_sounds.move(voice, 0, 0);
            return;
        }
        m_placed_voices.insert(voice);
        float volume = 0, pan = 0;
        if (!heard_at(m_instances[*instance].world, volume, pan)) volume = kFaintest;
        m_script_sounds.move(voice, volume, pan);
    };
    for (const auto& [key, voice] : m_script_voices) follow(key, voice);
    for (const auto& [key, loop] : m_loop_voices) follow(key, loop.voice);
}

void NeighborhoodView::silence_object(int16_t object)
{
    m_broadcasts.hide(object);
    if (!m_script_sounds.stop) return;
    const std::string mine = std::format("{}:", object);
    std::erase_if(m_script_voices, [&](const auto& v) {
        if (!v.first.starts_with(mine)) return false;
        m_script_sounds.stop(v.second);
        return true;
    });
    std::erase_if(m_loop_voices, [&](const auto& v) {
        if (!v.first.starts_with(mine)) return false;
        m_script_sounds.stop(v.second.voice);
        return true;
    });
}

int NeighborhoodView::skill_level_at_object(int16_t sim) const
{
    auto s = m_vm_objects.find(sim);
    if (s == m_vm_objects.end() || !s->second.person) return -1;
    const auto& pd = s->second.person_data;
    // The object it's on ("ci: Current Interaction Object ID", person data 80).
    constexpr size_t kCurrentObject = 80;
    if (pd.size() <= kCurrentObject) return -1;
    auto o = m_vm_objects.find(pd[kCurrentObject]);
    if (o == m_vm_objects.end()) return -1;
    // The skills it trains (its definition's skill flags: cooking, mechanical,
    // logic, body, creativity, charisma, study, cleaning) and where a Sim's
    // person data keeps each, 0 to 1000 (study has no skill of its own).
    constexpr size_t kSkillFlags = 0x59;
    constexpr int kSkillData[8] = {10, 12, 18, 17, 15, 11, -1, 9};
    const uint16_t flags = o->second.definition[kSkillFlags];
    for (size_t bit = 0; bit < 8; ++bit) {
        if (!(flags & (1u << bit)) || kSkillData[bit] < 0) continue;
        const size_t at = static_cast<size_t>(kSkillData[bit]);
        if (pd.size() <= at) return -1;
        return std::clamp(pd[at] / 100, 0, 10);
    }
    return -1;
}

std::string NeighborhoodView::voiced(const std::string& sound, uint16_t object_id) const
{
    if (sound.size() < 4 || lowercase(sound.substr(0, 4)) != "vox_") return sound;
    const Walker* sim = nullptr;
    for (const Walker& w : m_walkers) {
        if (w.object_id == object_id) sim = &w;
    }
    auto o = m_vm_objects.find(static_cast<int16_t>(object_id));
    if (!sim || o == m_vm_objects.end()) return sound;
    constexpr size_t kGender = 65; // 1 female
    const auto& pd = o->second.person_data;
    const char gender = pd.size() > kGender && pd[kGender] == 1 ? 'f' : 'm';
    const char age = walker_age(*sim);
    if (age == 'c') return sound + "_ca";
    if (age == 'p' || age == 'b') return sound + "_" + age;
    // Each Sim keeps one of the two voices the game has for its age and gender.
    const char voice = object_id % 2 ? 'b' : 'a';
    return std::format("{}_{}{}{}", sound, age, gender, voice);
}

void NeighborhoodView::stop_script_sounds()
{
    m_broadcasts.hide_all();
    if (m_script_sounds.stop) {
        for (const auto& [key, voice] : m_script_voices) m_script_sounds.stop(voice);
        for (const auto& [key, loop] : m_loop_voices) m_script_sounds.stop(loop.voice);
    }
    m_script_voices.clear();
    m_loop_voices.clear();
    m_placed_voices.clear();
}

void NeighborhoodView::play_effect_events(const Animation& animation, double from, double to, size_t instance)
{
    if (animation.events.empty() || from == to || instance >= m_instances.size()) return;
    const double a = from <= 0 ? -1.0 : from / Animation::kSecondsPerTick, b = to / Animation::kSecondsPerTick;
    for (const AnimationEvent& e : animation.events) {
        if (e.type != 8) continue;
        const bool hit = a <= b ? (e.tick > a && e.tick <= b) : (e.tick > a || e.tick <= b);
        if (!hit) continue;
        const std::string name = e.value("effectName"), op = lowercase(e.value("op"));
        if (name.empty()) continue;
        const std::string key = std::format("{}:{}", instance, lowercase(name));
        if (op.ends_with("start")) {
            // (One a script has going there already goes on.)
            const std::string bone = e.value("boneName");
            if (m_effect_bones.contains(key + "@" + lowercase(bone))) continue;
            // It's over by when the animation stops it, even if the animation
            // is cut short: a dollhouse stomped flat turns into the broken one
            // halfway, and its debris went on flying for good.
            SimAntics::EffectShow show;
            for (const AnimationEvent& until : animation.events) {
                if (until.type != 8 || until.tick <= e.tick || lowercase(until.value("effectName")) != lowercase(name)) continue;
                if (!lowercase(until.value("op")).ends_with("stop")) continue;
                constexpr double kSlack = 0.3; // seconds, for the event itself to do it
                show.ticks = static_cast<int>(std::ceil(((until.tick - e.tick) * Animation::kSecondsPerTick + kSlack) * 30));
                break;
            }
            start_lot_effect(key, name, bone_world(instance, bone), show);
            // One the animation leaves going, for another to stop, goes where
            // the Sim does: the ripples round a swimmer stayed by the ladder.
            const bool on_sim = std::ranges::any_of(m_walkers, [&](const Walker& w) { return w.instance == instance; });
            if (on_sim && show.ticks <= 0) m_effect_bones[key] = bone;
        } else if (op.ends_with("stop")) {
            stop_named_effect(key, op != "hardstop");
        }
    }
}

gfx::Mat4 NeighborhoodView::bone_world(size_t instance, const std::string& bone)
{
    if (instance >= m_instances.size()) return {};
    const gfx::Mat4& world = m_instances[instance].world;
    if (bone.empty()) return world;
    // A Sim: its bone as last posed.
    for (const Walker& w : m_walkers) {
        if (w.instance != instance) continue;
        const auto sim = m_animated_sims.find(w.model);
        if (sim == m_animated_sims.end()) return world;
        const int b = sim->second.rig.skeleton.find(bone);
        if (b < 0 || static_cast<size_t>(b) >= sim->second.last_pose.size()) return world;
        const SimTransform& t = sim->second.last_pose[static_cast<size_t>(b)];
        gfx::Mat4 at;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) at.m[c * 4 + r] = t.m[r][c];
        }
        return world * at;
    }
    // An object: the node its model names so (a slot for steam over a bath).
    const auto model = lot_model(instance);
    if (!model) return world;
    const auto node = model->nodes.find(lowercase(bone));
    if (node == model->nodes.end()) return world;
    const sg::Transform& t = node->second;
    return world * gfx::Mat4::translation(t.t[0], t.t[1], t.t[2]) * gfx::Mat4::rotation(t.q[0], t.q[1], t.q[2], t.q[3]);
}

std::shared_ptr<const Model> NeighborhoodView::lot_model(size_t instance)
{
    if (m_selected < 0 || instance < m_lot_contents_start) return nullptr;
    const size_t offset = instance - m_lot_contents_start;
    for (const Pickable& p : m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id]) {
        if (p.offset != offset) continue;
        std::string error;
        return m_models.load(p.resource + "_cres", error);
    }
    return nullptr;
}

void NeighborhoodView::stop_named_effect(const std::string& key, bool softly)
{
    stop_lot_effect(key, softly);
    std::erase_if(m_effect_bones, [&](const auto& e) {
        if (e.first != key && !e.first.starts_with(key + "@")) return false;
        stop_lot_effect(e.first, softly);
        return true;
    });
}

std::string NeighborhoodView::effect_place(size_t instance, const std::string& effect, const std::string& bone)
{
    // The bone the script names, if what it's on has it (a Sim always does);
    // else the slot the object's model keeps for the effect.
    const auto model = lot_model(instance);
    if (!model || (!bone.empty() && model->nodes.contains(lowercase(bone)))) return bone;
    const std::string slot = effect_slot(instance, effect);
    return slot.empty() ? bone : slot;
}

std::string NeighborhoodView::effect_slot(size_t instance, const std::string& effect)
{
    const auto model = lot_model(instance);
    if (!model) return {};
    const std::string wanted = lowercase(effect);
    for (const auto& [slot, name] : model->effects) {
        if (lowercase(name) == wanted) return slot;
    }
    return {};
}

void NeighborhoodView::run_script_events(Walker& w, const Animation& animation, double from, double to)
{
    if (!w.activity || !w.activity->thread || animation.events.empty() || from == to) return;
    SimAntics::Thread& t = *w.activity->thread;
    if (t.done || t.wait.kind != SimAntics::WaitKind::Animate || (!t.wait.event_tree && !t.wait.reach_pending)) return;
    const double a = from <= 0 ? -1.0 : from / Animation::kSecondsPerTick, b = to / Animation::kSecondsPerTick;
    // The bone an event names for what it snaps: "auSkel:__R_Hand_grip__" is the Sim's right hand.
    const auto hand_of = [](const AnimationEvent& e) {
        const std::string target = e.value("snapTargetSlot");
        std::string bone;
        if (const size_t colon = target.find(':'); colon != std::string::npos && lowercase(target.substr(0, colon)) == "auskel") {
            bone = target.substr(colon + 1);
            while (!bone.empty() && bone.front() == '_') bone.erase(bone.begin());
            while (!bone.empty() && bone.back() == '_') bone.pop_back();
        }
        return lowercase(bone);
    };
    for (const AnimationEvent& e : animation.events) {
        if (e.type != 1005 || !(e.tick > a && e.tick <= b)) continue;
        const std::string number = e.value("event");
        if (number.empty()) continue;
        int event = 0;
        if (std::from_chars(number.data(), number.data() + number.size(), event).ec != std::errc{}) continue;
        m_event_bone = hand_of(e);
        m_event_pose = e.value("snapObjectPose");
        // A reach's own animation: its "event=0" is where the hand takes the
        // piece (or lets it go). The hand and the pose it's held in come from
        // the events beside it ("visible in the sim's right hand").
        if (event == 0 && t.wait.reach_pending) {
            for (const AnimationEvent& o : animation.events) {
                if (o.type != 1005 || o.tick != e.tick || !m_event_bone.empty()) continue;
                if (std::string bone = hand_of(o); !bone.empty()) m_event_bone = std::move(bone), m_event_pose = o.value("snapObjectPose");
            }
            m_vm.finish_reach(t);
        }
        const auto parts = m_vm.run_event(t, static_cast<int16_t>(event));
        m_event_bone.clear();
        m_event_pose.clear();
        // On the look the script has just given it: the cereal's bowl comes in
        // with its new model, and a pose given the old one would be lost.
        if (!parts.empty()) update_script_graphics();
        for (const SimAntics::PlanStep& st : parts) {
            const Pickable* p = st.object_animation.empty() ? nullptr : animated_object(pickable_of(st.object), st.object_animation, w);
            if (p) play_object_animation(p->offset, p->resource, st.object_animation, false, st.mirrored, st.backwards);
        }
    }
}

void NeighborhoodView::place_contents(int16_t id, const gfx::Mat4& local, int level, bool held, int depth)
{
    auto o = m_vm_objects.find(id);
    if (o == m_vm_objects.end() || o->second.slot_contents.empty() || depth > 4 || m_script_lot == 0) return;
    const Pickable* holder = pickable_of(id);
    auto& pickables = m_lot_pickables[m_script_lot];
    auto& contents = m_lot_contents[m_script_lot];
    auto& levels = m_lot_levels[m_script_lot];
    for (size_t k = 0; k < o->second.slot_contents.size(); ++k) {
        const int16_t child = o->second.slot_contents[k];
        auto shown = m_script_pickables.find(child);
        if (!child || shown == m_script_pickables.end() || shown->second >= pickables.size()) continue;
        // (What's held is placed anew each frame, so it follows its holder's
        // own pose: a tray's carry pose sets it off from the hand, and the
        // ingredients stay on it.)
        const auto on = !holder ? std::nullopt : held ? posed_container_slot(o->second, *holder, static_cast<int>(k)) : container_slot(o->second, holder->resource, k);
        const gfx::Mat4 placed = on ? local * *on : local;
        Pickable& p = pickables[shown->second];
        p.local = placed;
        if (p.offset < contents.size()) contents[p.offset].world = m_lot_world * placed;
        if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) m_instances[instance].world = m_lot_world * placed;
        if (p.offset < levels.content_level.size()) levels.content_level[p.offset] = level;
        place_contents(child, placed, level, held, depth + 1);
    }
}

// The Sim's slot at its feet ("cuSkel:__cuSkel__" to its animations).
static constexpr size_t kFeetSlot = 17;

void NeighborhoodView::place_held_objects(const Walker& w, const SimSkeleton& skeleton, const std::vector<SimTransform>& pose)
{
    if (m_script_held.empty() || m_script_lot == 0) return;
    auto& pickables = m_lot_pickables[m_script_lot];
    auto& contents = m_lot_contents[m_script_lot];
    for (const auto& [id, holder] : m_script_held) {
        if (holder != static_cast<int16_t>(w.object_id)) continue;
        auto shown = m_script_pickables.find(id);
        if (shown == m_script_pickables.end()) {
            place_rig_contents(w, id);
            continue;
        }
        if (shown->second >= pickables.size()) continue;
        // In the hand it was put in (place_script_object).
        const auto bone_name = m_script_held_bone.find(id);
        int bone = bone_name != m_script_held_bone.end() ? skeleton.find(bone_name->second) : -1;
        if (bone < 0) bone = skeleton.find("r_hand");
        if (bone < 0 || static_cast<size_t>(bone) >= pose.size()) continue;
        gfx::Mat4 at;
        // (One in the slot at the Sim's feet, a stool it steps on, is on the
        // floor, not in a hand.)
        const auto o = m_vm_objects.find(holder);
        const bool at_feet = o != m_vm_objects.end() && o->second.slot_contents.size() > kFeetSlot && o->second.slot_contents[kFeetSlot] == id;
        if (!at_feet) {
            const SimTransform& t = pose[static_cast<size_t>(bone)];
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) at.m[c * 4 + r] = t.m[r][c];
            }
        }
        // (Held as the grip is turned: the object's own animation, its
        // carry pose, turns it in the hand.)
        const gfx::Mat4 world = m_instances[w.instance].world * at;
        Pickable& p = pickables[shown->second];
        p.local = m_lot_world.inverse() * world;
        if (p.offset < contents.size()) {
            contents[p.offset].world = world;
            contents[p.offset].shadows = false;
        }
        if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) {
            m_instances[instance].world = world;
            m_instances[instance].shadows = false;
        }
        place_contents(id, p.local, w.level, true);
    }
}

const SimSkeleton* NeighborhoodView::rig_skeleton(const VmObject& o)
{
    if (!o.private_group) return nullptr;
    if (auto it = m_rig_skeletons.find(o.private_group); it != m_rig_skeletons.end()) return it->second ? &*it->second : nullptr;
    std::optional<SimSkeleton> found;
    std::string error;
    // A model its list names that has bones but nothing to draw.
    if (auto data = m_resources.read({0x53545223, o.private_group, 0x85, 0}, error)) {
        if (auto list = StringTable::parse(*data, error)) {
            for (size_t k = 0; k < list->count(1) && !found; ++k) {
                const std::string name = list->get(k, 1).value_or("");
                if (name.empty() || model_id(name + "_cres") >= 0) continue;
                if (auto d = m_resources.read(key_from_name(name + "_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error)) {
                    if (auto c = sg::Collection::parse(*d, error)) {
                        SimSkeleton s = SimSkeleton::from(*c);
                        if (!s.bones.empty()) found = std::move(s);
                    }
                }
            }
        }
    }
    auto& kept = m_rig_skeletons[o.private_group] = std::move(found);
    return kept ? &*kept : nullptr;
}

void NeighborhoodView::place_rig_contents(const Walker& w, int16_t rig)
{
    const auto o = m_vm_objects.find(rig);
    if (o == m_vm_objects.end() || o->second.slot_contents.empty() || !w.activity || w.activity->animation_name.empty()) return;
    const SimSkeleton* skeleton = rig_skeleton(o->second);
    const ObjectDefinition* def = m_definitions.find(o->second.guid);
    if (!skeleton || !def) return;
    // The rig's half of what the Sim plays.
    const std::string& sim = w.activity->animation_name;
    std::shared_ptr<const Animation> anim;
    if (const size_t dash = sim.find('-'); (dash == 1 || (dash == 3 && sim[1] == '2')) && dash + 1 < sim.size()) {
        const char age = static_cast<char>(std::tolower(static_cast<unsigned char>(sim[0])));
        anim = animation(std::string("o2") + age + sim.substr(dash) + "_anim");
        if (!anim) anim = animation("o2a" + sim.substr(dash) + "_anim");
    }
    if (!anim) return; // (it holds where it was)
    const auto pose = pose_skeleton(*skeleton, *anim, static_cast<float>(w.activity->time / Animation::kSecondsPerTick), Animation::Skeletons::Object);
    auto& pickables = m_lot_pickables[m_script_lot];
    auto& contents = m_lot_contents[m_script_lot];
    for (size_t k = 0; k < o->second.slot_contents.size(); ++k) {
        const int16_t child = o->second.slot_contents[k];
        const auto bone_name = child ? slot_bone(*def, static_cast<int>(k)) : std::nullopt;
        const int bone = bone_name ? skeleton->find(*bone_name) : -1;
        if (bone < 0 || static_cast<size_t>(bone) >= pose.size()) continue;
        auto shown = m_script_pickables.find(child);
        if (shown == m_script_pickables.end() || shown->second >= pickables.size()) continue;
        const SimTransform& t = pose[static_cast<size_t>(bone)];
        gfx::Mat4 at;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) at.m[c * 4 + r] = t.m[r][c];
        }
        const gfx::Mat4 world = m_instances[w.instance].world * at;
        Pickable& p = pickables[shown->second];
        p.local = m_lot_world.inverse() * world;
        if (p.offset < contents.size()) contents[p.offset].world = world;
        if (const size_t instance = m_lot_contents_start + p.offset; instance < m_instances.size()) m_instances[instance].world = world;
    }
}

void NeighborhoodView::play_events(const Animation& animation, double from, double to, const gfx::Mat4& where, size_t instance)
{
    if (instance != SIZE_MAX) play_effect_events(animation, from, to, instance);
    if (!m_sound_player || animation.events.empty() || from == to) return;
    // From the very start, an event at tick 0 counts too.
    const double a = from <= 0 ? -1.0 : from / Animation::kSecondsPerTick, b = to / Animation::kSecondsPerTick;
    float volume = 0, pan = 0;
    if (!heard_at(where, volume, pan)) return;
    for (const AnimationEvent& e : animation.events) {
        const bool hit = a <= b ? (e.tick > a && e.tick <= b) : (e.tick > a || e.tick <= b);
        if (!hit) continue;
        const std::string sound = e.sound();
        if (sound.empty()) continue;
        const Walker* sim = nullptr;
        for (const Walker& w : m_walkers) {
            if (w.instance == instance) sim = &w;
        }
        // An object's loop (a car's engine, 23 seconds of it at the start of
        // every stretch it drives) goes on once however often it's asked
        // for, the script's own included, and stops with the animation.
        if (!sim && m_script_sounds.play && instance >= m_lot_contents_start && instance != SIZE_MAX && lowercase(sound).ends_with("_lp")) {
            const size_t offset = instance - m_lot_contents_start;
            const auto& pickables = m_lot_pickables[m_lots[static_cast<size_t>(m_selected)].id];
            const auto p = std::ranges::find_if(pickables, [&](const Pickable& q) { return q.offset == offset && q.object_id; });
            if (p != pickables.end()) {
                const std::string key = std::format("{}:{}", static_cast<int16_t>(p->object_id), lowercase(sound));
                const auto script = m_script_voices.find(key);
                if (script != m_script_voices.end() && m_script_sounds.playing(script->second)) continue;
                const auto own = m_loop_voices.find(key);
                if (own != m_loop_voices.end() && m_script_sounds.playing(own->second.voice)) continue;
                if (const int voice = m_script_sounds.play(sound, volume, pan, true, -1)) m_loop_voices[key] = {voice, offset};
                continue;
            }
        }
        m_sound_player(sim ? voiced(sound, sim->object_id) : sound, volume, pan);
    }
}

const std::vector<std::pair<uint32_t, std::vector<std::string>>>& NeighborhoodView::animation_lists()
{
    if (!m_animation_list_groups_found) {
        m_animation_list_groups_found = true;
        std::set<uint32_t> groups;
        for (const ResourceKey& k : m_resources.keys_of_type(type_ids::TextList)) {
            if (k.instance == 0x81) groups.insert(k.group);
        }
        for (uint32_t group : groups) {
            std::vector<std::string> names;
            for (const std::string& n : text_list(group, 0x81)) names.push_back(lowercase(n));
            m_animation_lists.emplace_back(group, std::move(names));
        }
    }
    return m_animation_lists;
}

void NeighborhoodView::match_get_in(const Walker& w, SimAntics::Plan& plan, int16_t object)
{
    // The game picks a get-in by the routing slot the Sim reached: a dining
    // chair has one from in front, one from each side and one from behind.
    // Each is played from the seat, turned the way the Sim faces, and
    // starts at its slot: take the one that starts nearest the Sim.
    auto sim = m_animated_sims.find(w.model);
    if (sim == m_animated_sims.end()) return;
    const SimSkeleton& skeleton = sim->second.rig.skeleton;
    for (SimAntics::PlanStep& st : plan.steps) {
        const std::string lower = lowercase(st.sim_animation);
        const size_t at = lower.find("-getin");
        if (!lower.starts_with("a2o-") || at == std::string::npos) continue;
        // Where it stands and faces, and the seat (where a script's Snap
        // Into put the Sim already, or the object's first container slot).
        float sx = w.x, sy = w.y, syaw = w.yaw;
        std::optional<std::array<float, 2>> seat;
        if (w.seated_in && w.got_in_from) {
            seat = std::array<float, 2>{w.x, w.y};
            sx = (*w.got_in_from)[0], sy = (*w.got_in_from)[1];
        } else {
            seat = slot_place(st.object ? st.object : object, 0);
        }
        if (!seat) continue;
        const float c = std::cos(syaw), s = std::sin(syaw);
        const std::string prefix = lower.substr(0, at + 6);
        for (const auto& [group, names] : animation_lists()) {
            if (std::find(names.begin(), names.end(), lower) == names.end()) continue;
            int best = -1;
            float best_score = 1e9f;
            for (size_t i = 0; i < names.size(); ++i) {
                const std::string& n = names[i];
                if (!n.starts_with(prefix)) continue;
                if (n.find("leaveout") != std::string::npos || n.find("-low") != std::string::npos || n.find("baby") != std::string::npos ||
                    n.find("fail") != std::string::npos) {
                    continue;
                }
                const auto anim = animation(text_entry(group, 0x81, static_cast<uint16_t>(i)) + "_anim");
                if (!anim) continue;
                const RootPlacement start = root_placement(skeleton, *anim, 0);
                if (!start.found) continue;
                const float wx = (*seat)[0] + c * start.x - s * start.y, wy = (*seat)[1] + s * start.x + c * start.y;
                const float score = std::hypot(wx - sx, wy - sy) + 0.3f * std::abs(std::remainder(start.yaw, 6.28318531f));
                if (score < best_score) {
                    best = static_cast<int>(i);
                    best_score = score;
                }
            }
            if (best >= 0 && names[static_cast<size_t>(best)] != lower) {
                const std::string name = text_entry(group, 0x81, static_cast<uint16_t>(best));
                log::debug("Getting in from where the Sim stands: {} instead of {} ({:.2f} off)", name, st.sim_animation, best_score);
                st.sim_animation = name;
                const std::string o = text_entry(group, 0x86, static_cast<uint16_t>(best));
                st.object_animation = o.empty() || o == "-" || o == "." ? std::string{} : o;
            }
            break;
        }
    }
}

SimAntics::Plan NeighborhoodView::animation_list_plan(const VmObject& object, const std::string& resource, const std::string& interaction)
{
    SimAntics::Plan out;
    // The interaction's first word ("Sleep", "Relax", "Sit") names its animations.
    std::string verb = lowercase(interaction.substr(0, interaction.find(' ')));
    std::erase_if(verb, [](char c) { return !std::isalpha(static_cast<unsigned char>(c)); });
    if (verb.size() < 3) return out;
    auto names_in = [&](uint32_t group) {
        std::vector<std::string> names;
        for (const std::string& n : text_list(group, 0x81)) names.push_back(lowercase(n));
        return names;
    };
    // Picks the get-in (or start) and loop from one group's list.
    auto from_group = [&](uint32_t group, const std::vector<std::string>& names, const std::string& stem) {
        auto find = [&](std::initializer_list<const char*> all, std::initializer_list<const char*> none = {}) -> int {
            for (size_t i = 0; i < names.size(); ++i) {
                const std::string& n = names[i];
                if (!n.starts_with("a2o-" + stem)) continue;
                bool ok = true;
                for (const char* w : all) ok = ok && n.find(w) != std::string::npos;
                for (const char* w : none) ok = ok && n.find(w) == std::string::npos;
                if (ok) return static_cast<int>(i);
            }
            return -1;
        };
        int in = find({verb.c_str(), "getin"});
        if (in < 0) in = find({verb.c_str(), "start"});
        if (in < 0) in = find({"getin"}, {"unmade", "jump", "fail", "baby"});
        const int loop = find({verb.c_str(), "loop"});
        if (in < 0 && loop < 0) return false;
        auto step = [&](int i) {
            SimAntics::PlanStep st;
            st.sim_animation = text_entry(group, 0x81, static_cast<uint16_t>(i));
            std::string o = text_entry(group, 0x86, static_cast<uint16_t>(i));
            if (!o.empty() && o != "-" && o != ".") st.object_animation = std::move(o);
            out.steps.push_back(std::move(st));
        };
        if (in >= 0) step(in);
        if (loop >= 0) step(loop);
        out.complete = false; // stays in the last pose or loop until told otherwise
        out.stopped = "from the object's animation list";
        return true;
    };
    for (uint32_t group : {object.semi_group, object.private_group}) {
        if (group && from_group(group, names_in(group), "")) return out;
    }
    // Objects that share another's code have no list of their own: use the
    // list of an object named like this one ("chairLivingColonial" plays the
    // "chairLiving" animations), longest match first.
    const std::string name = lowercase(resource);
    for (size_t length = name.size(); length >= 5; --length) {
        const std::string stem = name.substr(0, length);
        for (const auto& [group, names] : animation_lists()) {
            if (std::none_of(names.begin(), names.end(), [&](const std::string& n) { return n.starts_with("a2o-" + stem); })) continue;
            if (from_group(group, names, stem)) {
                log::debug("{}: using the animation list of group {:08X} ({})", resource, group, stem);
                return out;
            }
        }
    }
    return out;
}

} // namespace genie
