#pragma once

#include "content/model.h"
#include "content/neighborhood.h"
#include "content/neighborhood_decorations.h"
#include "content/resource_index.h"
#include "content/terrain.h"
#include "gfx/math.h"
#include "gfx/model_renderer.h"
#include "gfx/terrain_renderer.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

union SDL_Event;

namespace genie {

// 3D view of one neighborhood: terrain, water, roads, trees, props, bridges
// and lot buildings, with an orbit camera.
// Controls: right-drag or arrow keys/WASD to pan, left-drag or Q/E to rotate,
// mouse wheel to zoom. Pointing at a lot highlights it; clicking it opens
// the lot view (camera on that lot), and Esc goes back.
class NeighborhoodView {
public:
    explicit NeighborhoodView(const ResourceIndex& resources) : m_resources(resources), m_models(resources) {}
    bool init(std::string& error);
    bool open(const Neighborhood& hood, std::string& error);

    void handle_event(const SDL_Event& ev);
    void update(double dt);
    void draw(int width, int height);

    const std::string& name() const { return m_name; }

    // Leaves the lot view if one is open. Returns false if there was nothing to leave.
    bool on_escape();
    // Text for the on-screen label: the lot under the cursor or the open lot.
    std::string status_text() const;
    bool in_lot_view() const { return m_selected >= 0; }

private:
    void load_terrain_textures(const std::string& terrain_type);
    void load_decorations(const DbpfPackage& package, const std::string& terrain_type);
    void load_lots(const DbpfPackage& package, const Neighborhood& hood);
    void add_roads(const std::vector<RoadDecoration>& roads, const std::string& terrain_type);
    int model_id(const std::string& cres_name);
    int pick_lot(float nx, float ny) const;
    void select_lot(int index);
    void set_highlights();

    // A lot's footprint in the game's world space, for picking.
    struct LotRecord {
        int32_t id = 0;
        std::string name;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0, z = 0;
        size_t instance = 0;
        gfx::Mat4 world; // lot space -> game world space
        const DbpfPackage* package = nullptr;
    };
    void load_lot_contents(const LotRecord& lot);
    int architecture_model(const LotRecord& lot); // floors and walls; renderer model id, -1 if none
    void unload_lot_contents();
    size_t m_lot_contents_start = 0; // first instance belonging to the open lot

    const ResourceIndex& m_resources;
    ModelLibrary m_models;
    gfx::TerrainRenderer m_terrain;
    gfx::ModelRenderer m_model_renderer;
    std::vector<gfx::ModelInstance> m_instances;
    std::unordered_map<std::string, int> m_model_ids;
    std::unordered_map<uint32_t, std::string> m_objects; // neighborhood object guid -> model name
    bool m_objects_loaded = false;
    std::unordered_map<uint32_t, std::string> m_catalog_materials; // catalog guid -> material
    bool m_catalog_loaded = false;
    std::unordered_map<int32_t, int> m_architecture_models; // lot id -> renderer model id
    // Lot packages stay open: cached lot models refer to them for textures.
    std::unordered_map<std::string, std::unique_ptr<DbpfPackage>> m_lot_packages;
    gfx::OrbitCamera m_camera;
    std::string m_name;
    bool m_rotating = false;
    bool m_panning = false;

    std::vector<LotRecord> m_lots;
    int m_hovered = -1;
    int m_selected = -1;
    float m_drag = 0;               // mouse travel since the left button went down
    gfx::Mat4 m_inverse_vp;         // from the last frame, for picking
    gfx::OrbitCamera m_saved_camera; // neighborhood camera while a lot is open
    gfx::OrbitCamera m_camera_goal;  // camera eases toward this
    bool m_camera_moving = false;
};

} // namespace genie
