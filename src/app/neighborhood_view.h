#pragma once

#include "content/buy_catalog.h"
#include "content/lot_editing.h"
#include "content/lot_fences.h"
#include "content/lot_openings.h"
#include "content/lot_walkmap.h"
#include "content/lot_roof.h"
#include "content/model.h"
#include "content/neighborhood.h"
#include "content/neighborhood_decorations.h"
#include "content/object_interactions.h"
#include "content/simantics.h"
#include "content/resource_index.h"
#include "content/sim.h"
#include "content/string_table.h"
#include "content/terrain.h"
#include "app/ambience.h"
#include "app/camera_rig.h"
#include "app/cursors.h"
#include "app/game_clock.h"
#include "app/lot_levels.h"
#include "gfx/lighting.h"
#include "gfx/math.h"
#include "gfx/lot_terrain_renderer.h"
#include "gfx/model_renderer.h"
#include "gfx/terrain_renderer.h"

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

union SDL_Event;

namespace genie {

// 3D view of one neighborhood: terrain, water, roads, trees, props, bridges
// and lot buildings, with an orbit camera.
// Controls, as in the game: right-drag, arrow keys/WASD or the screen's edge
// to pan (Shift for faster), middle-drag or Ctrl + right-drag to turn and
// tilt, < and > for quarter turns, mouse wheel, Z/X or +/- to zoom, T and G
// for the top-down and 45-degree views; left-drag and Q/E also turn. In the
// lot view, Page Up/Down change floors, Home/End the wall mode, R the roof,
// and Enter centers on the picked Sim. Pointing at a lot highlights it;
// clicking it opens the lot view (camera on that lot), and Esc goes back.
class NeighborhoodView {
public:
    explicit NeighborhoodView(const ResourceIndex& resources) : m_resources(resources), m_models(resources) {}
    // The options: the mouse at the window's edge scrolls the camera; shadow
    // meshes under objects and Sims are drawn.
    void set_edge_scrolling(bool on) { m_edge_scrolling = on; }
    void set_shadows(bool on) { m_model_renderer.set_show_shadows(on); }
    ~NeighborhoodView();
    NeighborhoodView(const NeighborhoodView&) = delete;
    NeighborhoodView& operator=(const NeighborhoodView&) = delete;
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
    // The 3D models' draw counts since the last call (for the performance log).
    gfx::ModelRenderer::Stats take_render_stats() { return m_model_renderer.take_stats(); }
    // The neighborhood screen's interface: the lot under the cursor (its lot
    // id, 0 if none), opening a lot by id, and whether a click on a lot opens
    // it straight away, or, with a click handler set, hands the clicked lot's
    // id to the handler (the interface asks first, as the game does).
    int32_t hovered_lot_id() const { return m_hovered >= 0 && m_selected < 0 ? m_lots[static_cast<size_t>(m_hovered)].id : 0; }
    bool open_lot(int32_t id);
    void set_lot_click_handler(std::function<void(int32_t lot)> handler) { m_lot_click = std::move(handler); }
    // The lots a family lives on: each shows a green plumbob floating over it
    // in the neighborhood, as in the game.
    void set_family_lots(std::vector<int32_t> lots) { m_family_lots = std::move(lots); }
    // A family moving onto a lot from the Families bin: their Sims (by
    // character file) stand on the front walk by the mailbox when the lot
    // opens, as the game brings a new family in, and can be picked and played.
    // Call before open_lot(); once per lot (later calls are ignored). Returns
    // how many Sims were placed (those without a body to build are left out).
    size_t move_in_family(int32_t lot, const std::vector<std::filesystem::path>& characters);
    // Loading: builds the next lot not yet drawn in full (whatever its distance),
    // so nothing is left to build once the neighborhood is shown. False when all are built.
    bool load_next_lot_preview();
    // How many of the lots are built (0 to 1).
    float lot_previews_loaded() const;

    // An object's pie menu, open after clicking it with a Sim picked: its
    // interactions around the click (`x`, `y` as fractions of the window).
    // The application draws it (PieMenuView) and reports the choice.
    struct PieMenu {
        float x = 0, y = 0;
        std::vector<std::string> items;
        std::vector<bool> rejected; // the game's own check for it said no (drawn dimmed)
        std::vector<uint16_t> actions; // each item's action script (0 if unknown)
        // Each item's arguments for its action script: an entry a check
        // offered by name (a food on the fridge's menu) is about one thing.
        std::vector<std::vector<int16_t>> args;
        size_t object = 0; // in the open lot's pickable objects
    };
    const PieMenu* pie_menu() const { return m_pie ? &*m_pie : nullptr; }
    // Does pie menu item `item` (the picked Sim walks over and does it), or
    // with -1 just closes the menu.
    void choose_pie_item(int item);
    // The picked Sim's head for the open pie menu, drawn in the square of
    // window pixels centered on (cx, cy), `half` across from the center,
    // turned to look at (look_x, look_y). Call every frame: with no menu open
    // it lets go of the head's model.
    void draw_pie_head(int width, int height, float cx, float cy, float half, float look_x, float look_y);

    // Plays a sound the game names (an animation's sound event, such as
    // "door_open") at a volume and pan (-1 left .. 1 right); set by the application.
    using SoundPlayer = std::function<void(const std::string& name, float volume, float pan)>;
    void set_sound_player(SoundPlayer player) { m_sound_player = std::move(player); }

    // What the ambience hears around the camera: the neighborhood or the open
    // lot, the time of day, the zoom, how much is outdoors, trees and water nearby.
    AmbienceScene ambience_scene() const;

    // What the live-mode control panel shows.
    struct HudInfo {
        std::string clock;                // "Mon 9:05 am"
        int speed = 1;
        std::optional<int64_t> funds;     // the lot's family's money
        bool sim = false;                 // a Sim is picked
        char age = 'a';                   // b, p, c, t, a or e
        int aspiration = 0;               // the game's aspiration flags
        bool motives_known = false;
        std::array<float, 16> motives{};  // by the game's motive numbers, -100 to 100
        std::array<float, 16> motive_rates{}; // how fast each is changing now, a game hour
        std::filesystem::path character;  // the picked Sim's character file (its portrait)
        bool roofs = true;
        // The household, for the family portraits by the puck.
        struct Member {
            std::filesystem::path character;
            float mood = 0;
            bool selected = false;
            int walker = -1;
        };
        std::vector<Member> family;
        // The picked Sim's person data, by the game's numbers (2 nice, 3 active,
        // 5 playful, 6 outgoing, 7 neat, 9-18 skills, 70 zodiac, ...); empty
        // when not known.
        std::vector<int16_t> person_data;
        // The picked Sim's job, from its career's tables.
        struct Job {
            std::string title;
            int level = 0;
            int salary = 0;          // a day
            int start_hour = 0, hours = 0;
            int work_days = 0;       // bit 0 Sunday .. bit 6 Saturday
        };
        std::optional<Job> job;
        // Whom the picked Sim knows, best liked first.
        struct Relation {
            std::filesystem::path character;
            int daily = 0, lifetime = 0;
            uint32_t flags = 0;      // the game's state bits (see Relationship)
            bool household = false;  // lives with the picked Sim
        };
        std::vector<Relation> relations;
    };
    HudInfo hud_info() const;
    // A catalog picture of a model (a CRES name without "_cres"): the object
    // from the front left and a little above, as Buy mode shows it, on a
    // see-through background. `size` x `size` RGBA, top row first. Call
    // with the GL context current, between frames.
    bool render_thumbnail(const std::string& model, int size, std::vector<uint8_t>& rgba);
    // A floor or wall covering's catalog picture: its material's texture,
    // square (a wall's from its top), `size` x `size` RGBA.
    bool material_thumbnail(const std::string& material, bool wall, int size, std::vector<uint8_t>& rgba);
    // A texture's picture for the catalog (roof patterns), `size` pixels square.
    bool texture_thumbnail(const std::string& texture, int size, std::vector<uint8_t>& rgba);
    // Buy mode on the open lot (buy_mode.cpp): time stops; a catalog object
    // held follows the mouse, snapped to the tiles, and a click puts it down
    // (paid for from the family's funds); , and . turn it, and dragging with
    // the button held turns it to face the mouse. Without one held, a click
    // picks up an object on the lot to move it, and Delete sells it.
    void set_buy_mode(bool on);
    bool buy_mode() const;
    // Starts placing a catalog object; false when it can't be (not Buy mode,
    // not an object, can't be afforded, no model).
    bool hold_purchase(const BuyItem& item);
    bool holding_purchase() const;
    // What's being placed or pointed at, and the keys, for the status line.
    std::string buy_status() const;
    // Build mode on the open lot (build_mode.cpp): the Wall and Room tools
    // (drag to build, Ctrl-drag to take down), floor coverings (drag a
    // rectangle; Shift fills a room; Ctrl takes floor up) and wall coverings
    // (click a wall's side; Shift does the whole room), paid for from the
    // family's funds, with undo and redo. The lot's walls, floors and walk
    // map are rebuilt after each change; changes last while genie runs.
    void set_build_mode(bool on);
    bool build_mode() const;
    // Starts using a Build catalog item as the tool; false when it isn't
    // one this can use yet.
    bool hold_build_tool(const BuyItem& item);
    bool holding_build_tool() const;
    void drop_build_tool();
    bool build_undo();
    bool build_redo();
    std::string build_status() const;
    enum class HudCommand { Pause, Speed1, Speed2, Speed3, RotateLeft, RotateRight, ZoomIn, ZoomOut, WallsDown, WallsCutaway, WallsUp, Roof, FloorUp, FloorDown, SelectSim };
    // `sim` is the household member's walker for SelectSim.
    void hud_command(HudCommand command, int sim = -1);

private:
    void load_terrain_textures(const std::string& terrain_type);
    void load_decorations(const DbpfPackage& package);
    void load_lots(const DbpfPackage& package, const Neighborhood& hood);
    // The neighborhood's road tiles, at the height of the lots they cross:
    // after load_lots().
    void add_roads(const std::vector<RoadDecoration>& roads, const std::string& terrain_type);
    std::vector<RoadDecoration> m_road_tiles; // from load_decorations() until add_roads()
    int model_id(const std::string& cres_name);
    // The model without the wall-shadow parts that `keep` doesn't list (one
    // flag per wall-shadow part, in mesh order); -1 if unavailable.
    // `cutout`: a sink's mask, cutting the hole for it in a counter's top.
    int model_variant(const std::string& cres_name, const std::vector<bool>& keep, const std::string& cutout = {});
    void cut_counter_top(ModelMesh& mesh, const std::string& mask);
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
        float top = 0;   // the top of its imposter, game world height
    };
    void load_lot_contents(const LotRecord& lot);
    // Floors, walls (with holes for `openings`) and roofs, as models for each
    // floor and wall mode, into `levels`; false if the lot has none.
    bool architecture_pieces(const LotRecord& lot, const std::vector<WallOpening>& openings, std::vector<bool>& cut, LotLevels& levels);
    // Shows or hides the open lot's roofs (walls up either way).
    void show_roofs(bool shown);
    bool m_roofs_shown = false;
    // The lot view's floor and walls: the wall mode, the floor looked at
    // (an index into the lot's levels) and the camera's direction (0-7) for cutaway.
    void set_wall_mode(WallMode mode);
    void set_view_level(int level);
    int camera_quadrant() const;
    void show_lot_view(); // shows and hides the lot's models to match
    void show_walkers();  // hides Sims above the floor looked at
    void center_on_sim();
    void set_camera_limits();
    WallMode m_wall_mode = WallMode::Cutaway;
    int m_view_level = 0;
    int m_view_quadrant = 0;
    std::unordered_map<int32_t, LotLevels> m_lot_levels; // lot id -> its floors and wall views
    // Opening a lot: the game's fly-in, from high over the lot down to the
    // street in front of it (its mailbox), with every wall and roof up; then
    // the play camera settles in close by the front, in the wall mode last used.
    std::unordered_map<int32_t, size_t> m_lot_mailbox; // lot id -> its mailbox, among the lot's contents
    void start_lot_intro();
    void end_lot_intro();
    bool m_lot_intro = false;
    WallMode m_intro_wall_mode = WallMode::Cutaway;
    int m_intro_view_level = 0;
    gfx::OrbitCamera m_intro_play_camera;
    // The lot's live objects and its architecture, ready to draw.
    std::vector<gfx::ModelInstance> build_lot_contents(const LotRecord& lot);
    void unload_lot_contents();
    // The open lot's own painted ground and its water, replacing the
    // imposter's low-detail ground.
    void load_lot_ground(const LotRecord& lot);
    gfx::LotTerrainRenderer m_lot_terrain;
    gfx::Mat4 m_lot_world;          // lot space -> scene, for the lot's ground and water
    size_t m_hidden_imposter = SIZE_MAX; // instance hidden while its lot is open

    // Lots near the camera drawn in full (their floors, walls, roofs, objects
    // and ground) instead of their imposters: see lot_previews.cpp.
    struct LotPreview {
        enum class State { None, Built, Failed };
        State state = State::None;
        std::vector<gfx::ModelInstance> instances;
        int merged = -1; // the instances merged into one model, drawn in their place (-1: none)
        std::unique_ptr<gfx::LotTerrainRenderer> ground; // null: the imposter's ground stays
        std::vector<gfx::PointLight> lamps; // its lamps (scene space), lit at night
    };
    std::vector<LotPreview> m_previews;            // per entry of m_lots
    std::vector<gfx::ModelInstance> m_preview_draw; // this frame's preview models
    float lot_distance(const LotRecord& lot) const; // from the camera
    bool preview_shown(size_t index) const;
    void build_lot_preview(size_t index);
    void update_lot_previews();
    // The full lots' ground and models, or (`water`) their pools and ponds.
    // `lamps` are all the scene's lamps: each lot is lit by those nearest it.
    void draw_lot_previews(const gfx::Mat4& vp, const std::vector<gfx::PointLight>& lamps, bool water);
    size_t m_lot_contents_start = 0; // first instance belonging to the open lot

    // Build mode (build_mode.cpp).
    struct BuildTool {
        enum class Kind { None, Wall, Room, Floor, WallCovering, Fence, Terrain, Roof } kind = Kind::None;
        std::string name;
        uint32_t guid = 0; // a fence's style
        std::string value; // the covering (floor or wall map value)
        int price = 0;     // per wall segment, floor tile or wall side
    };
    BuildTool m_build_tool;
    uint32_t m_build_roof_pattern = kDefaultRoofStyle; // for roofs on a lot that has none yet
    bool m_build_mode = false;
    int m_build_resume_speed = 1;
    bool m_build_dragging = false;
    bool m_build_erasing = false; // Ctrl held when the drag began
    lot_edit::GridPoint m_build_from, m_build_to; // corners (walls) or tiles (floors)
    int m_build_level = 0;
    int m_build_preview = -1;   // renderer model of what the drag would build (-1: none)
    bool m_build_preview_ok = true;
    int m_build_preview_count = 0; // segments or tiles the drag would change
    std::string m_build_why;    // why the drag can't be done
    int m_build_preview_bad = -1; // what the drag can't build, shown red (-1: none)
    int m_build_cursor = -1;      // the Wall and Room tools' corner marker
    // Before a drag: the corner, tile or wall side under the mouse, previewed.
    bool m_build_hovering = false;
    int m_build_hover_line = -1, m_build_hover_side = 0;
    // The build grid on the floor looked at (-1: none yet), and what it's for.
    int m_build_grid = -1, m_build_grid_level = -1;
    int32_t m_build_grid_lot = 0;
    // Lots changed in Build mode: their architecture as it now is.
    std::unordered_map<int32_t, LotArchitecture> m_edited_arch;
    std::unordered_map<int32_t, ArchitectureHistory> m_build_history;
    // Build mode's steps in the order they were made, for Undo and Redo: a
    // change to the architecture (its state is in m_build_history), or a
    // door, window, staircase or other object bought, moved or sold.
    struct BuildStep {
        enum Kind { Arch, Bought, Moved, Sold } kind = Arch;
        size_t pickable = 0;
        gfx::Mat4 before, after; // Moved: where it stood, and stands
        int64_t money = 0;       // Bought: its price; Sold: what it sold for
    };
    std::unordered_map<int32_t, std::vector<BuildStep>> m_build_steps, m_build_undone;
    // Called by Buy mode's placing and selling while in Build mode.
    void note_build_step(const BuildStep& step);
    // Undoes (or does again) an object's step.
    void replay_object_step(const BuildStep& step, bool undo);
    bool arch_undo();
    bool arch_redo();
    std::unordered_map<int32_t, bool> m_room1_left; // each lot's room-side convention
    // The doors and windows cutting each lot's walls (from build_lot_contents).
    std::unordered_map<int32_t, std::vector<WallOpening>> m_lot_openings;
    // The lot's instances that show its fences' rails and posts, by their
    // offset in its contents (Build mode builds them again after an edit).
    std::unordered_map<int32_t, std::vector<size_t>> m_lot_fence_slots;
    // A lot's architecture: as Build mode left it, or as saved.
    std::optional<LotArchitecture> lot_architecture(const LotRecord& lot, std::string& error) const;
    bool build_event(const SDL_Event& ev);
    bool build_point(float nx, float ny, float& x, float& y) const;
    void update_build_preview();
    void clear_build_preview();
    void update_build_hover(float nx, float ny);
    // The grid of tiles shown in Build mode, made again when the floor looked
    // at or the lot changes.
    void update_build_grid();
    void clear_build_grid();
    void finish_build_drag();
    // The wall line (on the floor looked at) under the cursor, and the side
    // of it facing the camera; -1 if none.
    int wall_at_cursor(float nx, float ny, int& side) const;
    // Applies a change to the open lot: `edit` changes the architecture and
    // returns its cost (negative: a refund); nothing is kept if it changes
    // nothing or can't be afforded.
    // Adds an empty floor level over the open lot's top one, to build on.
    bool add_build_level();
    bool apply_build_edit(const std::function<std::optional<int64_t>(LotArchitecture&, lot_edit::LineMap&)>& edit);
    // Rebuilds the open lot's floors, walls and roofs and its walk map after
    // a change; `map` says where the old wall lines went, `ground` that the
    // ground was levelled.
    void rebuild_architecture(const lot_edit::LineMap* map, bool ground = false);
    void draw_build_preview(const gfx::Mat4& vp, const gfx::Lighting& light, const std::vector<gfx::PointLight>& lamps);
    // Drawn last, over everything: what the drag can't build on the street
    // and sidewalk. Returns whether anything was drawn.
    bool draw_build_overlay(const gfx::Mat4& vp, const gfx::Lighting& light, const std::vector<gfx::PointLight>& lamps);

    const ResourceIndex& m_resources;
    bool m_edge_scrolling = true;
    ModelLibrary m_models;
    SimBuilder m_sim_builder{m_resources, m_models};
    // Renderer model id for a Sim by character file (-1 when it can't be built).
    int sim_model_id(const std::filesystem::path& character_file);
    // Sims that play an animation, by renderer model id: their own copy of
    // the model's vertices, re-skinned each frame.
    struct AnimatedSim {
        Model model;
        SimRig rig;
        std::shared_ptr<const Animation> animation;
        std::shared_ptr<const Animation> walk; // null when the Sim can't walk
        float walk_speed = 0;                  // units per second
        float height = 1.7f;                   // top of the head (hair included), standing
        float phase = 0; // seconds, so Sims don't breathe in step
        float posed_top = 1.7f; // top of the posed body, for the plumbob over a sitting Sim
    };
    std::unordered_map<int, AnimatedSim> m_animated_sims;
    std::unordered_map<std::string, std::shared_ptr<const Animation>> m_animations; // by name; null when missing
    std::shared_ptr<const Animation> animation(const std::string& name);
    // Poses the open lot's Sims for the current time.
    void animate_sims(double dt);
    double m_animation_time = 0;
    double m_since_posed = 0;
    // A Characters folder's files by Sim GUID (read once per folder).
    const std::unordered_map<uint32_t, std::filesystem::path>& characters_by_guid(const std::filesystem::path& folder);
    std::map<std::filesystem::path, std::unordered_map<uint32_t, std::filesystem::path>> m_characters_by_guid;
    gfx::TerrainRenderer m_terrain;
    gfx::ModelRenderer m_model_renderer;
    std::vector<gfx::ModelInstance> m_instances;
    std::unordered_map<std::string, int> m_model_ids;
    std::unordered_map<uint32_t, std::string> m_objects; // neighborhood object guid -> model name
    bool m_objects_loaded = false;
    std::unordered_map<uint32_t, std::string> m_catalog_materials; // catalog guid -> material
    bool m_catalog_loaded = false;
    std::unordered_map<uint32_t, FenceStyle> m_fence_styles; // fence catalog guid -> models
    bool m_fence_styles_loaded = false;
    std::unordered_map<uint32_t, RoofStyle> m_roof_styles; // roof style guid -> textures
    bool m_roof_styles_loaded = false;
    std::unordered_map<int32_t, std::vector<gfx::ModelInstance>> m_lot_contents; // lot id -> what the lot view draws
    // What Sims walk around on a lot: object footprints and doors, by lot id.
    struct LotWalkInputs {
        std::vector<LotWalkMap::Footprint> objects;
        std::vector<LotWalkMap::Passage> passages;
        std::vector<LotWalkMap::StairPiece> stairs;
    };
    std::unordered_map<int32_t, LotWalkInputs> m_lot_walk_inputs;
    // Objects a click can pick, by lot id: where they are in the lot's
    // contents and in lot space.
    struct Pickable {
        size_t offset = 0; // in the lot's contents (instances)
        std::string resource;
        gfx::Mat4 local;   // model space -> lot space
        uint16_t object_id = 0; // the game's id for it on the lot
    };
    std::unordered_map<int32_t, std::vector<Pickable>> m_lot_pickables;
    // The lot's Sims' object ids, by their offset in the lot's contents.
    std::unordered_map<int32_t, std::unordered_map<size_t, uint16_t>> m_lot_sim_ids;
    std::unordered_map<int32_t, std::unordered_map<size_t, std::filesystem::path>> m_lot_sim_files;

    // The game's behaviour scripts, run against the open lot's objects as the
    // game saved them: for now, to check which interactions are offered.
    BehaviorLibrary m_behaviors{m_resources};
    ObjectDefinitions m_definitions{m_resources};
    std::unordered_map<int16_t, VmObject> m_vm_objects;
    std::map<std::filesystem::path, std::unordered_map<uint32_t, std::vector<int16_t>>> m_person_data; // by neighbourhood folder
    // The open lot's neighbourhood: Sims' neighbor ids by GUID, their relationships, and character files by GUID.
    std::unordered_map<uint32_t, uint16_t> m_neighbor_ids;
    std::unordered_map<uint16_t, std::vector<std::pair<uint16_t, Relationship>>> m_relationships;
    std::unordered_map<uint32_t, std::filesystem::path> m_hood_characters;
    // A career's job at one level, by (career GUID << 8 | level).
    std::optional<HudInfo::Job> job(uint32_t career, int level, bool female) const;
    mutable std::unordered_map<uint64_t, std::optional<HudInfo::Job>> m_jobs;
    std::optional<int64_t> m_lot_funds; // the open lot's family's money
    // The game's globals (time, speed, utilities, ...) as scripts read them.
    void set_script_globals();
    SimAntics m_vm{m_behaviors, [this](int16_t id) -> VmObject* {
        auto it = m_vm_objects.find(id);
        return it == m_vm_objects.end() ? nullptr : &it->second;
    }};
    void load_vm_objects(const LotRecord& lot);
    // Models' bounds in their own space, leaving out shadows and glows, by renderer model id.
    std::unordered_map<int, std::array<float, 6>> m_model_bounds;
    void note_bounds(int id, const Model& model);
    // The offscreen target catalog pictures are drawn in (render_thumbnail).
    unsigned m_thumb_fbo = 0, m_thumb_color = 0, m_thumb_depth = 0;
    int m_thumb_size = 0;
    // Catalog models without their shadows, by name (renderer model id, -1 if none).
    std::unordered_map<std::string, std::pair<int, std::array<float, 6>>> m_thumb_models;
    ObjectInteractions m_interactions{m_resources};
    std::optional<PieMenu> m_pie;
    // The pie menu's copy of the picked Sim, posed with the game's pie menu
    // expression and its head turned to the cursor (pie_head.cpp).
    struct PieHead {
        int model = -1;     // in m_model_renderer
        int source = -1;    // the Sim's own model (key in m_animated_sims)
        Model copy;         // the copy's meshes, skinned each frame
        std::shared_ptr<const Animation> expression;
        double start = 0;   // m_animation_time when it opened
        double last = 0;    // m_animation_time when it was last drawn
        float yaw = 0, pitch = 0; // the head's turn now, easing toward the cursor
    };
    std::optional<PieHead> m_pie_head;
    void release_pie_head();
    // Buy mode (buy_mode.cpp).
    struct BuyHeld {
        bool from_lot = false;   // picked up from the lot (moving), else bought from the catalog
        size_t pickable = 0;     // from_lot: in the lot's pickables
        uint32_t guid = 0;
        std::string name, resource;
        int model = -1;
        int price = 0;
        std::optional<std::array<float, 4>> footprint; // on the floor, its own space
        std::array<float, 4> outline{};                 // what it covers on the plan, its own space
        bool on_wall = false;    // hangs on a wall (nothing of it near the floor)
        int quarter = 0;         // quarter turns of its yaw
        float x = 0, y = 0, z = 0;
        int level = 0;
        bool on_lot = false;     // the mouse is over the lot
        bool valid = false;      // it can go down here
        std::string why;         // why not
        std::vector<std::array<int, 2>> tiles; // the tiles it covers, for the grid under it
    };
    std::optional<BuyHeld> m_buy_held;
    // Doors, windows and arches (build_mode.cpp), placed as Buy mode places
    // what hangs on walls: whether one can go where `h` is (a plain wall
    // behind each tile it takes, no other door or window there).
    bool opening_ok(const BuyHeld& h, std::string& why) const;
    // Where each door and window on the open lot stands, as last cut.
    struct OpeningSpot {
        std::string resource;
        float x = 0, y = 0, z = 0, yaw = 0;
        bool operator==(const OpeningSpot&) const = default;
    };
    std::unordered_map<int32_t, std::vector<OpeningSpot>> m_opening_spots;
    std::vector<OpeningSpot> opening_spots() const;
    // After one is placed, moved, picked up or sold: the wall holes and the
    // doorways Sims walk through follow, and the lot is rebuilt.
    void sync_openings();
    // Straight staircases (build_mode.cpp): whether one can go where `h` is
    // (a floor level above, floor to step on at its foot and its head, no
    // wall across its steps).
    bool stairs_ok(const BuyHeld& h, std::string& why) const;
    // After an edit: the open lot's fence rails and posts, from its wall
    // graph's fence lines (build_mode.cpp).
    void rebuild_fences(const LotRecord& lot, LotLevels& levels, std::vector<gfx::ModelInstance>& contents, const gfx::Mat4& world);
    // After stairs are placed, moved or sold: the flights Sims climb follow,
    // and the floor over new steps is cut away (sync_openings calls it).
    void sync_stairs();
    bool m_buy_mode = false;
    int m_buy_resume_speed = 1;
    bool m_buy_rotating = false;
    std::array<float, 2> m_buy_anchor{};
    int m_buy_hover = -1;              // pickable under the hand
    int m_buy_grid_ok = -1, m_buy_grid_bad = -1; // the tile marks under what's held (renderer ids)
    int buy_grid_model(bool ok);
    void buy_sound(const char* name);
    LotWalkMap m_buy_floor;            // the open lot's floors, without objects
    std::unordered_set<size_t> m_buy_session; // pickables bought since Buy mode opened (full refund)
    struct Bought {
        size_t offset = 0; // in the lot's contents
        uint32_t guid = 0;
        int16_t object_id = 0;
    };
    std::unordered_map<int32_t, std::vector<Bought>> m_lot_bought;        // by lot id
    std::unordered_map<int32_t, std::unordered_set<uint16_t>> m_lot_sold; // object ids, by lot id
    bool buy_event(const SDL_Event& ev);
    void set_up_held(BuyHeld& h);
    void update_purchase();
    // A wall-hung object's place on the wall nearest the mouse; false when there's none near.
    bool wall_spot(float nx, float ny, int level, float px, float py, BuyHeld& h) const;
    bool place_purchase();
    void cancel_purchase();
    bool placement_ok(const BuyHeld& h, std::string& why) const;
    int cursor_floor(float nx, float ny, int level, float& x, float& y) const;
    std::optional<size_t> movable_object_at(float nx, float ny) const;
    bool object_in_use(size_t pickable) const;
    void show_lot_object(size_t pickable, bool shown);
    void set_buy_hover(int pickable);
    int object_value(size_t pickable) const;
    bool sell_object(size_t pickable);
    void add_bought_vm_object(uint32_t guid, int16_t object_id);
    void restore_buy_changes(const LotRecord& lot);
    void rebuild_walk_map();
    void draw_purchase(const gfx::Mat4& vp, const gfx::Lighting& light, const std::vector<gfx::PointLight>& lamps);
    // The pickable object under the cursor ray (a, b in lot space); -1 if none.
    int pick_object(const gfx::Vec3& a, const gfx::Vec3& b) const;
    // Walls and floors of each lot (lot space, 9 floats a triangle), and
    // where along a ray the first of them is (2 if none).
    std::unordered_map<int32_t, std::vector<float>> m_lot_solid_triangles;
    float first_solid_hit(const gfx::Vec3& a, const gfx::Vec3& b) const;
    // Sends the picked Sim to stand by the object to do `action`, then
    // (with `tree`, the interaction's action script) do it.
    void go_to_object(size_t object, const std::string& action, uint16_t tree = 0, int walker = -1, std::vector<int16_t> args = {});
    bool pie_event(const SDL_Event& ev);
    // A model's footprint on the floor (its own space), by renderer model id;
    // nothing for models that stand on nothing (hanging, flat or wall-mounted).
    std::unordered_map<std::string, std::optional<std::array<float, 4>>> m_footprints;
    std::optional<std::array<float, 4>> footprint_of(const std::string& cres_name);

    // An interaction being done: the game's action script run live (a
    // SimAntics thread, which waits while its animations play), or, when
    // that can't get going, worked out ahead (SimAntics::plan) and played
    // step by step; the Sim placed in the object's own space.
    struct Activity {
        size_t object = 0;   // in the lot's pickables
        size_t instance = 0; // the object's instance
        std::string name;
        uint16_t tree = 0;   // the action script
        std::optional<SimAntics::Thread> thread; // live
        bool animation_wait = false; // the thread waits for the Sim's animation to end
        double wait_left = 0;        // seconds left of a timed wait (ticks, idling, an object's animation)
        double elapsed = 0;          // seconds since it started
        double since_interrupted = 0;
        bool getting_out = false;    // after a script that left the Sim seated (or lying down): getting up
        bool routing = false;        // walking to (or turning at) a spot the script asked for
        // The get-in that seated the Sim (or laid it down), while it's there.
        std::optional<SimAntics::PlanStep> seated;
        bool standing_to_route = false; // getting up first, then walking to the spot
        SimAntics::Plan plan;
        size_t step = 0;
        double time = 0; // seconds into the current step's animation
        std::shared_ptr<const Animation> animation; // the Sim's, this step
        bool looping = false; // the last step of a plan that was cut off repeats
        bool holding = false; // the last step ends in a pose to stay in (sitting, lying down)
        bool placed = false;
        gfx::Mat4 anchor;     // where the Sim's animations are played from
    };

    // Sims on the open lot that can be sent walking.
    struct Walker {
        size_t instance = 0; // in m_instances
        int model = -1;
        float x = 0, y = 0, z = 0, yaw = 0; // lot space; yaw turns the Sim's +Y (its front)
        int level = 0;
        uint16_t object_id = 0; // the Sim's id on the lot
        bool household = true;  // one of the lot's family, so it can be picked
        std::filesystem::path character; // its character file
        bool motives_known = false;
        std::array<float, 16> motives{};
        std::vector<LotWalkMap::Waypoint> path;
        LotWalkMap::Waypoint from; // where the current leg of the path began
        size_t next = 0;
        double walk_time = 0;
        std::string action;   // what the Sim is on its way to do ("Sit")
        bool face = false;    // turn to `face_yaw` once there
        float face_yaw = 0;
        bool walking() const { return next < path.size(); }
        // The interaction to start on arriving (pending_tree 0: none).
        uint16_t pending_tree = 0;
        size_t pending_object = 0;
        std::vector<int16_t> pending_args; // its action script's arguments
        std::optional<Activity> activity;
        // What to do once the interaction being done has wound down.
        struct Queued {
            bool walk = false; // to a spot, else to an object
            size_t object = 0;
            std::string action;
            uint16_t tree = 0;
            std::vector<int16_t> args;
            int level = 0;
            float x = 0, y = 0;
        };
        std::optional<Queued> queued;
    };
    LotWalkMap m_walk_map;
    std::vector<Walker> m_walkers;
    int m_selected_sim = -1; // index into m_walkers
    void set_up_walkers(const LotRecord& lot);
    void move_walkers(double dt);
    void place_walker(const Walker& w);
    void select_sim(int index);
    // The Sim under the cursor (an index in m_walkers), or -1.
    int walker_at(float nx, float ny) const;
    void hover_sim(int index);
    int m_hovered_sim = -1;
    // The object last asked about for the cursor, and whether it has a pie menu.
    int m_cursor_object = -1;
    bool m_cursor_object_has_menu = false;
public:
    // Which of the game's cursors fits what a click at (nx, ny) would do
    // (view_cursor.cpp). `over_panel` is true when the mouse is over the interface.
    CursorKind cursor_kind(float nx, float ny, bool over_panel);
private:
    void start_activity(Walker& w);
    // The script-ahead way (SimAntics::plan); false when there's nothing to play.
    bool start_planned_activity(Walker& w, const Pickable& p, uint16_t tree, Activity a);
    void begin_step(Walker& w);
    void end_activity(Walker& w);
    // Asks a live interaction to wind down, then do `next`; false when it can't be asked.
    bool interrupt_activity(Walker& w, Walker::Queued next);
    // A Sim left seated (or lying down) by its script gets up: the get-in's
    // way back. False when there's no such animation.
    bool get_up(Walker& w);
    void walk_to(Walker& w, int level, float x, float y);
    // Takes up what a live interaction's script waits for now.
    void follow_script(Walker& w);
    // Sends a Sim to the routing slot a script asked for, by its object:
    // true when it has somewhere to walk (or turn), false when it's there.
    bool route_to_slot(Walker& w, const SimAntics::Wait& wait);
    // Plays an animation a script asked for; false when it takes no time.
    bool play_script_animation(Walker& w, const SimAntics::PlanStep& step);
    // Where objects and Sims are, for scripts; objects scripts made.
    void set_up_script_hooks();
    std::unordered_set<int16_t> m_script_objects;
    // Objects scripts made that are shown on the lot: their pickables (on
    // the lot they were made on), and which are held by whom.
    int32_t m_script_lot = 0;
    std::unordered_map<int16_t, size_t> m_script_pickables;
    std::unordered_map<int16_t, int16_t> m_script_held;
    // The bone of its holder each held object goes with (a Sim's hand).
    std::unordered_map<int16_t, std::string> m_script_held_bone;
    // While an animation's event runs its script: the bone the event names
    // for what it snaps ("r_hand_grip"), empty if none.
    std::string m_event_bone;
    // Runs the script events of the animation a Sim's script waits on,
    // between two times (seconds) of it.
    void run_script_events(Walker& w, const Animation& animation, double from, double to);
    // Moves held objects to their holder's bones, as the Sim is posed.
    void place_held_objects(const Walker& w, const SimSkeleton& skeleton, const std::vector<SimTransform>& pose);
    // Parts of multi-tile objects the lot didn't save, made up for scripts: the saved part each goes with.
    std::unordered_map<int16_t, int16_t> m_virtual_parts;
    bool place_script_object(int16_t id, SimAntics::Put how, int16_t ref, int slot = 0);
    void hide_script_object(int16_t id);
    void forget_script_objects();
    // The model an object's definition shows (its first model name), if it's one to draw.
    std::string script_object_model(const VmObject& o);
    int16_t m_next_script_object = 32000;
    const Pickable* pickable_of(int16_t object_id) const;
    // How a Sim's animation with an object sits in the object's space.
    gfx::Mat4 animation_anchor(const Walker& w, const Animation& animation, const std::string& name);
    // Where the Sim's root is now (lot-world space), its animation's pose included.
    gfx::Mat4 sim_root_world(const Walker& w) const;
    // Where to play the Sim's next animation from, so it starts where the
    // Sim is (call before the activity's animation is changed).
    gfx::Mat4 place_animation(Walker& w, const Animation& next, const std::string& name);
    void advance_activities(double dt, double game_hours = 0);
    // A plan from the object's own animation list (STR# 0x81) by the
    // interaction's name: its get-in or start, then its loop. Empty if none fit.
    SimAntics::Plan animation_list_plan(const VmObject& object, const std::string& resource, const std::string& interaction);
    // Groups with an adult animation list (STR# 0x81), found on first use.
    std::vector<std::pair<uint32_t, std::vector<std::string>>> m_animation_lists; // lowercase names by group
    bool m_animation_list_groups_found = false;
    const std::vector<std::pair<uint32_t, std::vector<std::string>>>& animation_lists();
    std::vector<std::string> text_list(uint32_t group, uint16_t table); // a whole STR#
    // Swaps a plan's get-in for the object's one that starts at its front.
    void prefer_front_get_in(const Walker& w, SimAntics::Plan& plan);
    // An entry of a text list (STR#), cached; empty when there's none.
    std::string text_entry(uint32_t group, uint16_t table, uint16_t index);
    std::map<uint64_t, std::optional<StringTable>> m_text_lists;

    // Objects playing their own animations (a door swinging, a drawer
    // sliding). Each gets its own copy of its model, posed from the rest pose
    // by its skeleton; copies are kept by lot and place in the lot's contents.
    struct AnimatedObject {
        int model = -1; // the copy's renderer id
        Model rest;
        Model posed;
        SimSkeleton skeleton;
        std::shared_ptr<const Animation> animation;
        double time = 0;
        bool loop = false;
        bool settled = true; // the pose shown is the animation's last
    };
    std::unordered_map<uint64_t, AnimatedObject> m_animated_objects; // by lot id << 32 | offset
    // Starts an object (by its offset in the open lot's contents) playing an
    // animation; false when the object can't move that way.
    bool play_object_animation(size_t offset, const std::string& resource, const std::string& animation, bool loop = false);
    void reset_object_pose(size_t offset);
    void animate_objects(double dt);
    // Doors on a lot, opened as Sims come through.
    struct Door {
        size_t offset = 0;
        std::string resource;
        float x = 0, y = 0, z = 0, yaw = 0;
        bool two_tile = false;
        int open = 0; // 0 shut, 1 swung one way, -1 the other
    };
    std::unordered_map<int32_t, std::vector<Door>> m_lot_doors;
    void update_doors();
    SoundPlayer m_sound_player;
    // Plays the sound events of `animation` between two times (seconds; a
    // smaller `to` means it looped), heard from `where` (an instance's world position).
    void play_events(const Animation& animation, double from, double to, const gfx::Mat4& where);
    // A click in the lot view: picks a Sim, or sends the picked one to the
    // clicked spot. False when the click did neither.
    bool click_in_lot(float nx, float ny);

    // Live mode: the time of day (running while a lot is open), the light it
    // gives, and lamps that light up at night.
    GameClock m_clock;
    gfx::Lighting m_lighting;
    // Where each model's lamp glows are, in its own space (by renderer model
    // id); models without any are absent.
    std::unordered_map<int, std::vector<gfx::Vec3>> m_glow_points;
    void note_glows(int id, const Model& model);
    std::vector<gfx::PointLight> lamps_near_camera() const;
    // Every lamp lit at night (none by day): the neighborhood's own (street
    // lamps), the open lot's and those of lots drawn in full. Scene space.
    std::vector<gfx::PointLight> scene_lamps() const;
    // The renderers' share of `lamps`: those nearest `to` (scene space).
    static std::vector<gfx::PointLight> nearest_lamps(std::vector<gfx::PointLight> lamps, const gfx::Vec3& to);

    // The plumbob over the picked Sim, spinning slowly.
    int m_plumbob_model = -1;
    float m_plumbob_base = 0;   // its lowest point in its own space
    gfx::Vec3 m_plumbob_middle; // the middle of its outline, in its own space
    size_t m_plumbob_instance = SIZE_MAX;
    float m_plumbob_spin = 0;
    void place_plumbob();
    // Loads the plumbob's model once (for the picked Sim and over lots); false without one.
    bool load_plumbob();
    float m_plumbob_height = 0; // its height in its own space

    // The neighborhood's plumbobs, one over each lot a family lives on, as
    // the game shows them (lot_plumbobs.cpp).
    std::vector<int32_t> m_family_lots;
    // Sims who moved in from the bin, by lot: their character files (see lot_residents.cpp).
    std::unordered_map<int32_t, std::vector<std::filesystem::path>> m_lot_residents;
    std::vector<gfx::ModelInstance> m_lot_plumbobs;
    float m_lot_plumbob_spin = 0;
    void update_lot_plumbobs(double dt);
    std::unordered_map<std::string, std::optional<OpeningShape>> m_opening_shapes; // door/window name -> measured shape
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
    CameraRig m_rig;                 // moves m_camera smoothly
    bool m_orbiting = false;         // middle or Ctrl + right button held

    // Ambience (ambience_probe.cpp): where the neighborhood's water and trees
    // are, and which of the open lot's tiles are outdoors or under water.
    void index_hood_ambience(const NeighborhoodTerrain& terrain);
    void index_hood_flora(const std::vector<ObjectDecoration>& flora);
    void index_lot_ambience(int32_t lot, const LotArchitecture& arch, const std::vector<float>& water_vertices);
    struct HoodAmbience {
        int grid_w = 0, grid_h = 0;
        std::vector<uint8_t> water;     // per terrain vertex: below the sea
        int cells_w = 0, cells_h = 0;
        std::vector<uint16_t> flora;    // trees per 64-unit cell
    } m_hood_ambience;
    struct LotAmbience {
        int32_t lot = 0;
        int width = 0, height = 0;
        std::vector<uint8_t> outdoor;   // per ground-level tile, x-major
        std::vector<uint8_t> water;
    } m_lot_ambience;
    std::function<void(int32_t)> m_lot_click;
};

} // namespace genie
