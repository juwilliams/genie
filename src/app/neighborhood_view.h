#pragma once

#include "content/neighborhood_households.h"
#include "content/empty_lots.h"
#include "content/neighborhood_catalog.h"
#include "content/family_ties.h"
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
#include "content/wants.h"
#include "app/ambience.h"
#include "app/broadcasts.h"
#include "app/camera_rig.h"
#include "app/cursors.h"
#include "app/game_clock.h"
#include "app/lot_levels.h"
#include "app/notice.h"
#include "app/question_dialog.h"
#include "gfx/lighting.h"
#include "gfx/math.h"
#include "gfx/lot_terrain_renderer.h"
#include "gfx/model_renderer.h"
#include "gfx/terrain_renderer.h"

#include <array>
#include <deque>
#include <filesystem>
#include <fstream>
#include <chrono>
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

// What groceries are bought in and brought home in ("accessoryMarketBasket").
inline constexpr uint32_t kShoppingBasket = 0x0C84B6F7;

struct LotGround;
struct HoodEffects;
struct EffectsDirectory;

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
    // The options' Reflections: mirrors on the open lot show the room.
    void set_reflections(bool on) { m_reflections = on; }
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
    // Back to the neighbourhood from the open lot; false if none is open.
    bool leave_lot();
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
    // Called now and then (at most every 100 ms) during long work such as
    // building a big lot, so the window can keep answering the system.
    void set_busy_handler(std::function<void()> handler) { m_busy = std::move(handler); }
    // The lots a family lives on: each shows a green plumbob floating over it
    // in the neighborhood, as in the game.
    void set_family_lots(std::vector<int32_t> lots) { m_family_lots = std::move(lots); }

    // The animation lab (animation_lab.cpp): one Sim doing one interaction
    // with one object, with what the animation system is fed and does drawn
    // over the lot. F9 shows it in any lot, F10 pauses the game, F11 steps
    // a frame, F12 plays at a quarter of the speed.
    struct LabRequest {
        std::string object;      // part of the object's model name ("chairDining"; "chairDining#1" for the second); empty: watch whatever the Sims do
        std::string interaction; // its pie menu name ("Sit")
        int sim = -1;            // which of the lot's Sims; -1: the family's first adult
        std::filesystem::path log_path; // what the lab records, a JSON line each; empty: not written
        std::string cancel; // cancel the Sim's interaction as an animation with this in its name starts ("+seconds" after it)
        std::vector<std::string> then; // more "object:Interaction" for the same Sim, each once it has nothing left to do
    };
    // Starts the interaction once the open lot (--lot) is ready.
    void start_lab(LabRequest request);
    // The interaction sweep (interaction_sweep.cpp): once the lot is open,
    // the lab's Sim does every interaction its objects offer, one after
    // another; what each needed that genie can't do yet is written to
    // `path` (a JSON line each) and ranked in "<path>.summary.md".
    // `catalog`: over what Buy mode sells, not the lot's own objects; part
    // `part` of `parts`, and only models with `only` in their name.
    enum class SweepOver { Lot, Catalog, Socials };
    struct SweepOptions {
        std::filesystem::path path;
        SweepOver over = SweepOver::Lot;
        int part = 1, parts = 1;
        int from = 1; // the catalog object to start at, to go on with a sweep that was cut off
        std::string only; // part of a model's name, or a social's
        std::string as;   // the Sim's age: "toddler", "child", "teen", "adult" (also ""), "elder"
    };
    void start_sweep(SweepOptions options);
    bool sweep_done() const { return m_sweep_done; }
    // What the lab draws over the lot, in window pixels.
    struct LabOverlay {
        struct Mark {
            float x = 0, y = 0, size = 6;
            std::array<uint8_t, 4> color{};
            std::string label;
        };
        struct Line {
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            std::array<uint8_t, 4> color{};
            bool dotted = false;
        };
        std::vector<Mark> marks;
        std::vector<Line> lines;
        std::vector<std::string> text; // the numbers panel
    };
    LabOverlay lab_overlay(int width, int height);
    // A family moving onto a lot from the Families bin: their Sims (by
    // character file, or with the body Create a Sim made) stand on the front
    // walk by the mailbox when the lot opens, as the game brings a new family
    // in, and can be picked and played. Call before open_lot(); once per lot
    // (later calls are ignored). Returns how many Sims were placed (those
    // without a body are left out).
    size_t move_in_family(int32_t lot, const std::vector<MovingSim>& sims);
    // A Sim the scripts brought before, out of the world again.
    int16_t out_of_world(int16_t sim);
    // A neighbor brought onto the open lot by a script (lot_residents.cpp):
    // its Sim, out of sight until placed. Its object id.
    std::optional<int16_t> add_neighbor_sim(int16_t neighbor);
    // The template of the job (a firefighter) a character was made from.
    const ObjectDefinition* job_template(const std::filesystem::path& character);
    // A new empty lot from the Lots & Houses bin (lot_placement.cpp): while
    // an `a` x `b` lot (as the bin names it; 0 x 0 for none) is carried, its
    // footprint follows the mouse over the neighborhood, green where it can
    // go and red where it can't. A click where it can go holds it there and
    // calls the placed handler (the interface asks its name); create_lot()
    // then makes it a lot of the neighborhood and returns its id (0 if it
    // couldn't be made), or cancel_lot_placement() lets it follow the mouse again.
    void set_lot_placement(int a, int b);
    void set_lot_placed_handler(std::function<void()> handler) { m_lot_placed = std::move(handler); }
    int32_t create_lot(const std::string& name, bool community);
    void cancel_lot_placement();
    bool placing_lot() const { return m_placing.has_value() && m_selected < 0; }
    bool lot_held() const { return m_site_held; }
    // Decorating the neighborhood from the Decorations panel
    // (hood_decorations.cpp): a decoration from the catalog to put down
    // (`guid`), the Hand or the Eyedropper, or none. Kept for the session.
    void set_decoration_tool(DecorationTool tool, uint32_t guid = 0);
    DecorationTool decoration_tool() const { return m_deco_tool; }
    uint32_t decoration_held() const; // what follows the mouse (0: nothing)
    void set_decoration_hidden(bool hidden); // the mouse is over a panel
    bool undo_decoration();
    bool redo_decoration();
    bool can_undo_decoration() const;
    bool can_redo_decoration() const;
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
        uint16_t sim = 0;  // a Sim's socials instead: its id on the lot (socials.cpp)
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
    // Sounds scripts start and stop (a piano's music): play one (looping or
    // not) and give its voice (0 for none), stop a voice, and whether a
    // voice still plays.
    struct ScriptSounds {
        // level: the player's skill (0 to 10) for sounds that go by it, else -1.
        std::function<int(const std::string& name, float volume, float pan, bool loop, int level)> play;
        std::function<void(int voice)> stop;
        std::function<bool(int voice)> playing;
        std::function<void(int voice, float volume, float pan)> move; // it is now heard from elsewhere
        // A sound at hand (a TV programme's), from so many seconds in.
        std::function<int(std::shared_ptr<const PcmSound> sound, double from, float volume, float pan)> play_sound;
    };
    void set_script_sounds(ScriptSounds sounds) { m_script_sounds = std::move(sounds); }
    // The TV channels and video games the lot's screens show; `res` is the game's TSData/Res folder.
    void load_broadcasts(const std::filesystem::path& res);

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
        std::shared_ptr<const std::vector<uint8_t>> portrait; // or a new Sim's head shot, as for Member
        bool roofs = true;
        int wall_mode = 1;                // the Wall Display button's mode: 0 down, 1 cutaway, 2 up, 3 roof
        // The household, for the family portraits by the puck.
        struct Member {
            std::filesystem::path character;
            float mood = 0;
            bool selected = false;
            int walker = -1;
            // A new Sim with no character file yet: its head shot (64x64
            // RGBA), with character a name standing for it.
            std::shared_ptr<const std::vector<uint8_t>> portrait;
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
            int family = 0;          // how they're related (see Relationship::family), 0 if not
        };
        std::vector<Relation> relations;
        // The picked Sim's action queue, as the game shows it in the top left
        // corner: what it's doing now first, then what it will do in turn.
        struct Action {
            std::string name;                // the interaction ("Sit", "Go Here")
            std::string model;               // the object's model (a CRES name without "_cres"), for its picture
            std::filesystem::path character; // or the Sim it's with, for its portrait
            bool walk = false;               // Go Here: to a spot on the floor
            bool autonomous = false;         // the Sim's own idea (free will), not the player's
            bool active = false;             // being done now
            bool cancelled = false;          // cancelled, winding down
        };
        std::vector<Action> queue;
        // The picked Sim's Wants and Fears panel (sim_wants.cpp): four wants,
        // then three fears, as the game rolled them.
        struct Want {
            bool fear = false;
            bool empty = true;
            uint32_t want = 0;            // the want's GUID
            uint32_t serial = 0;          // changes whenever the slot's content does
            bool fulfilled = false;       // emptied because it came true
            bool locked = false;
            uint32_t primary_icon = 0, secondary_icon = 0; // ui.package images (group 0x499DB772)
            uint32_t string_set = 0;      // its text (Text/Wants.package)
            std::string name;             // the designers' name, should the text be missing
            int points = 0;               // aspiration points (negative for a fear)
            bool power = false;           // a big one: drawn on the yellow burst
            std::filesystem::path sim;    // the Sim it's about ($Neighbor), its character file
            std::string object_model;     // the object it's about, pictured where the want has no icon of its own
            uint32_t category = 0;        // the buy category it's about ($ObjectType)
            std::string object;           // the object, skill or career it's about ($Object, $Skill, $CareerTrack)
            int number = 0;               // its number ($Money, $Level)
        };
        std::vector<Want> wants;
        uint32_t wants_owner = 0;         // the GUID of the Sim they're for
        bool female = false;
    };
    HudInfo hud_info() const;
    // The notifications for the HUD's tray (sim_notices.cpp), oldest first,
    // once each: what the lot's scripts put up with Dialog's text
    // notifications, change or take down (by the notice's script_id).
    struct NoticeEvent {
        enum class Kind { Show, Modify, Append, Stop } kind = Kind::Show;
        Notice notice;
    };
    std::vector<NoticeEvent> take_notices();
    // A shop's food dialog a Sim of the family is at, for the HUD to put up:
    // time stands still until it's answered. (Only once asks_for_food(true)
    // says there is a panel for it; else what fills the fridge is bought.)
    struct FoodRequest {
        int have = 0, unit_cost = 0, delivery = 0, room = 0;
    };
    void asks_for_food(bool panel) { m_food_panel = panel; }
    std::optional<FoodRequest> food_request() const;
    // The units to buy; negative when cancelled.
    void answer_food(int units);
    // Something else a Sim's script asks the player (sim_notices.cpp), with
    // the same standing still; the answer is the button's place.
    std::optional<Question> question();
    void answer_question(int button);
    // Puts up one of the game's own (not a script's); returns its script_id.
    int post_notice(Notice notice);
    // The lot's neighbourhood's family trees, for the family tree popup.
    const FamilyGraph& family_graph() const { return m_family_graph; }
    // Picks the lot's first Sim when none is picked (--family-tree). False
    // when the lot has no Sims yet.
    bool pick_first_sim_if_none();
    // The Wants and Fears panel's right-click: holds a want or fear of the
    // picked Sim so it doesn't change (or lets it go). False when it can't
    // (every hold in use, an empty slot).
    bool toggle_want_lock(bool fear, size_t slot);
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
    enum class HudCommand { Pause, Speed1, Speed2, Speed3, RotateLeft, RotateRight, ZoomIn, ZoomOut, WallsDown, WallsCutaway, WallsUp, Roof, FloorUp, FloorDown, SelectSim, CancelAction,
        BrushSmall, BrushMedium, BrushLarge };
    // `sim` is the household member's walker for SelectSim, and the place in
    // the picked Sim's action queue for CancelAction (0: what it's doing now).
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
    // A neighborhood decoration's: one that plays an effect (a waterfall, a
    // flock of birds) shows that instead of its marker's meshes.
    int decoration_model(const std::string& cres_name);
    // The model without the wall-shadow parts that `keep` doesn't list (one
    // flag per wall-shadow part, in mesh order); -1 if unavailable.
    // `cutout`: a sink's mask, cutting the hole for it in a counter's top.
    // `materials`: what its mesh groups (lower case, "" for all) wear in
    // place of their own.
    using Materials = std::map<std::string, std::string>;
    int model_variant(const std::string& cres_name, const std::vector<bool>& keep, const std::string& cutout = {}, const Materials& materials = {});
    // What each variant left out, by its model id: an object that starts
    // moving gets its own copy made the same way (no wall shadows where no
    // wall stands, the hole in the counter still cut).
    struct VariantRecipe {
        std::vector<bool> keep;
        std::string cutout;
        Materials materials;
    };
    std::unordered_map<int, VariantRecipe> m_variant_recipes;
    // A variant's model made from the whole one.
    Model made_model(const Model& model, const VariantRecipe& recipe);
    // What a lot saved an object wearing, less what changes nothing or isn't
    // to be had. Not a lamp's: genie lights those itself.
    Materials saved_materials(const std::string& resource, const std::vector<std::pair<std::string, std::string>>& saved, const Model& model);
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
        // The GUIDs of the household living there (its family record's
        // members): its Sims are the ones the player picks and plays.
        std::vector<uint32_t> household;
        bool community = false;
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
    // `paint`: the ground's paints to show instead (a stroke being made).
    void load_lot_ground(const LotRecord& lot, const GroundPaint* paint = nullptr);
    // Terrain paints (build_mode.cpp): the stroke being dragged (lot space),
    // the lot's own paints before any, and the stroke shown on the ground.
    std::vector<std::array<float, 2>> m_paint_stroke;
    GroundPaint own_ground_paint(const LotRecord& lot) const;
    // The lot's own water levels (lot_edit::lot_water), read once.
    std::vector<float> own_ground_water(const LotRecord& lot) const;
    mutable std::unordered_map<int32_t, std::vector<float>> m_own_water;
    // The terrain brush's radius (tiles), as the Terrain panel's brush sizes set it.
    float m_brush_radius = lot_edit::kPaintRadius;
    void preview_paint_stroke();
    std::unordered_map<std::string, gfx::LotTerrainRenderer::Image> m_ground_images; // ground textures, by name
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
        std::optional<std::array<float, 4>> cutout; // with pools or ponds: where its own ground shows instead of the neighborhood's
    };
    std::vector<LotPreview> m_previews;            // per entry of m_lots
    std::vector<gfx::ModelInstance> m_preview_draw; // this frame's preview models
    float lot_distance(const LotRecord& lot) const; // from the camera
    bool preview_shown(size_t index) const;
    // The neighborhood's ground inside a lot (scene min x, min z, max x,
    // max z), a touch in from its edges.
    static std::array<float, 4> ground_cutout(const LotRecord& lot, const LotArchitecture& arch);
    // The neighborhood's ground gives way to the open lot's own and to that
    // of neighbours with water, whose beds lie under it.
    void cut_out_lots();
    std::optional<std::array<float, 4>> m_lot_cutout; // the open lot's
    void build_lot_preview(size_t index);
    void update_lot_previews();
    // The full lots' ground and models, or (`water`) their pools and ponds.
    void draw_lot_previews(const gfx::Mat4& vp, const gfx::LampGrid* lamps, bool water);
    size_t m_lot_contents_start = 0; // first instance belonging to the open lot
    std::vector<bool> m_cut_hidden;  // open lot's contents hidden only by a cut wall

    // Build mode (build_mode.cpp).
    struct BuildTool {
        enum class Kind { None, Wall, Room, Floor, WallCovering, Fence, Terrain, Roof, Platform, Paint } kind = Kind::None;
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
    void draw_build_preview(const gfx::Mat4& vp, const gfx::Lighting& light, const gfx::LampGrid* lamps);
    // Drawn last, over everything: what the drag can't build on the street
    // and sidewalk. Returns whether anything was drawn.
    bool draw_build_overlay(const gfx::Mat4& vp, const gfx::Lighting& light, const gfx::LampGrid* lamps);

    const ResourceIndex& m_resources;
    bool m_edge_scrolling = true;
    ModelLibrary m_models;
    SimBuilder m_sim_builder{m_resources, m_models};
    // Renderer model id for a Sim by character file (-1 when it can't be built).
    // `outfit`: which of the Sim's outfits, by its flag (1 everyday);
    // `uniform`: the group of an outfit object whose clothes it wears instead.
    int sim_model_id(const std::filesystem::path& character_file, uint32_t outfit = 1, uint32_t uniform = 0);
    std::map<std::filesystem::path, uint32_t> m_character_outfits; // which outfits each has, by flag
    // Sims that play an animation, by renderer model id: their own copy of
    // the model's vertices, re-skinned each frame.
    struct AnimatedSim {
        Model model;
        SimRig rig;
        std::shared_ptr<const Animation> animation;
        std::shared_ptr<const Animation> walk; // null when the Sim can't walk
        float walk_speed = 0;                  // units per second
        std::shared_ptr<const Animation> swim; // its stroke
        float height = 1.7f;                   // top of the head (hair included), standing
        float phase = 0; // seconds, so Sims don't breathe in step
        float posed_top = 1.7f; // top of the posed body, for the plumbob over a sitting Sim
        // Its limbs' IK at the last pose (for the animation lab), in the
        // space of `ik_space` (its animation's, mirrored when `ik_mirrored`).
        std::vector<IkTrace> ik_trace;
        gfx::Mat4 ik_space;
        bool ik_mirrored = false;
        std::vector<SimTransform> last_pose; // its bones, as last posed (where effects start)
    };
    std::unordered_map<int, AnimatedSim> m_animated_sims;
    std::unordered_map<std::string, std::shared_ptr<const Animation>> m_animations; // by name; null when missing
    std::shared_ptr<const Animation> animation(const std::string& name);
    // Whether the game has it, without loading it or noting that it's missing.
    bool has_animation(const std::string& name) const;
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
        // How the lot saved its model posed (the handset lifted onto its
        // phone's cradle), until something moves it.
        gfx::Mat4 saved_pose{};
        bool as_saved = true; // shown so
    };
    std::unordered_map<int32_t, std::vector<Pickable>> m_lot_pickables;
    // Where the lot saved each object, drawn or not (the parts of a tree or
    // a staircase, objects with no model): scripts measure distances to
    // them all. By the game's object id.
    struct SavedSpot {
        float x = 0, y = 0, z = 0;
    };
    std::unordered_map<int32_t, std::unordered_map<int16_t, SavedSpot>> m_lot_saved_spots;
    // The lot's Sims' object ids, by their offset in the lot's contents.
    std::unordered_map<int32_t, std::unordered_map<size_t, uint16_t>> m_lot_sim_ids;
    std::unordered_map<int32_t, std::unordered_map<size_t, std::filesystem::path>> m_lot_sim_files;

    // The game's behaviour scripts, run against the open lot's objects as the
    // game saved them: for now, to check which interactions are offered.
    BehaviorLibrary m_behaviors{m_resources};
    mutable ObjectDefinitions m_definitions{m_resources};
    std::unordered_map<int16_t, VmObject> m_vm_objects;
    double m_lockout_ticks = 0; // game ticks not yet taken off objects' lockout counts
    std::map<std::filesystem::path, std::unordered_map<uint32_t, std::vector<int16_t>>> m_person_data; // by neighbourhood folder
    // The open lot's neighbourhood: Sims' neighbor ids by GUID, their relationships, and character files by GUID.
    std::unordered_map<uint32_t, uint16_t> m_neighbor_ids;
    std::unordered_map<uint16_t, std::vector<std::pair<uint16_t, Relationship>>> m_relationships;
    std::filesystem::path m_relationships_of; // the neighborhood they were read for: they go on from there
    std::unordered_map<uint32_t, std::filesystem::path> m_hood_characters;
    // Each neighbor's template GUID (what an NPC was made from), read from
    // its character file when a script first asks.
    std::unordered_map<uint32_t, uint32_t> m_neighbor_templates;
    FamilyGraph m_family_graph;
    // A career's job at one level, by (career GUID << 8 | level).
    std::optional<HudInfo::Job> job(uint32_t career, int level, bool female) const;
    mutable std::unordered_map<uint64_t, std::optional<HudInfo::Job>> m_jobs;
    std::optional<int64_t> m_lot_funds; // the open lot's family's money
    std::optional<uint32_t> m_lot_family; // the open lot's family record
    int16_t m_hood_number = 1;            // N001 is 1
    // The game's globals (time, speed, utilities, ...) as scripts read them.
    void set_script_globals();
    SimAntics m_vm{m_behaviors, [this](int16_t id) -> VmObject* {
        auto it = m_vm_objects.find(id);
        return it == m_vm_objects.end() ? nullptr : &it->second;
    }};
    void load_vm_objects(const LotRecord& lot);
    // Dialog's text notifications (sim_notices.cpp): the scripts' messages
    // with their tokens filled in, waiting for the HUD.
    std::vector<NoticeEvent> m_notices;
    int m_next_notice = 1;
    int script_notice(const SimAntics::Notification& n);
    std::string offered_name(const SimAntics::ActionString& a, int16_t me); // "Read to $Object" as the menu shows it
    std::string fill_notice_tokens(const SimAntics::Notification& n);
    std::string notice_name(int16_t object, bool full = false);
    // A trip by taxi: who's going, from which lot, and the community lot
    // they're at (0 while the player picks one).
    struct Trip {
        int32_t home = 0;
        int32_t at = 0;
        std::vector<MovingSim> sims;
        std::string names;
        // The family's money and record, as they go: what's spent on the
        // trip comes off it, and is what they have when they're home.
        std::optional<int64_t> funds;
        std::optional<uint32_t> family;
        bool got_out = false;   // of the taxi that brought them to `at`
        bool returning = false; // driven off from a community lot, for home or another one
    };
    std::optional<Trip> m_trip;
    std::optional<Trip> m_trip_over; // for the lot they're home on, as it opens
    std::optional<int16_t> m_trip_leaving; // a Sim set off: the lot closes once this update is done
    void start_trip(int16_t sim);
    // Everyone on the trip has been driven off the community lot: one of
    // them. The taxi's scripts end with it off the lot, and the visit is over.
    std::optional<int16_t> trip_driven_off();
    // The Sim out of what it was doing and of the taxi, which goes, so that
    // the lot can be kept without either.
    void send_off(int16_t sim);
    // Before the community lot closes: what the trip has changed of the Sims
    // on it (needs, skills) and of the family's money.
    void note_trip();
    void end_trip_visit(); // the visitors leave the community lot (closed by then)
    // Sims (their GUIDs) home from a trip: what they bought comes in with
    // them (lot_residents.cpp), once their lot is open.
    std::vector<uint32_t> m_shopping_home;
    // Sims (their GUIDs) who come by taxi once the lot is open, and those on
    // their way: where to stand if the taxi can't bring them.
    struct Arrival {
        uint16_t sim = 0;
        int level = 0;
        float x = 0, y = 0, z = 0, yaw = 0;
        double since = 0; // m_animation_time when the taxi was sent for
        int16_t controller = 0; // the travel controller running it
    };
    std::vector<uint32_t> m_to_arrive;
    std::vector<Arrival> m_arrivals;
    bool m_food_panel = false; // asks_for_food
    double m_asked_for = 0;    // how long a question has been up
    int16_t m_starting_hidden = 0; // the Sim whose script on something not on show is starting
    void arrive_by_taxi();
    void update_arrivals();
    void bring_in_shopping();
    bool hook_notices();
    bool m_notices_hooked = hook_notices(); // after m_vm, which it hooks
    void start_live_mode(const LotRecord& lot);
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
        // Where it can go (buy_slots.cpp): bit n - 1 for places of kind n
        // (container_slot_kinds), bit 0 the floor.
        uint16_t heights = 1;
        // The slot under the mouse it would go in (a counter's top, the space
        // under it): whose, by its id for scripts (0: none), and where that is.
        int16_t holder = 0;
        int slot = -1;
        int16_t last_holder = 0; // it's turned to face as a holder does on reaching it
        gfx::Mat4 slot_place;
        bool slot_free = false;
        // What stands on it, moved along: pickables, and where from it.
        std::vector<std::pair<size_t, gfx::Mat4>> carried;
    };
    std::optional<BuyHeld> m_buy_held;
    // Where what's held stands: on the floor, on a wall or in a slot.
    static gfx::Mat4 held_place(const BuyHeld& h);
    // The heights an object can be put down at, as its Init sets them.
    uint16_t object_heights(uint32_t guid);
    std::unordered_map<uint32_t, uint16_t> m_object_heights; // by GUID
    // The slot under the mouse `h` can go in, if any: what's under it, or
    // for what can't stand on the floor, the nearest to it.
    bool find_slot(float nx, float ny, BuyHeld& h);
    bool slot_is_free(const VmObject& holder, const std::vector<int>& kinds, size_t slot, int16_t held) const;
    std::unordered_map<uint32_t, std::vector<int>> m_slot_kinds; // container_slot_kinds, by GUID
    void snap_held(float x, float y); // what's held, over whole tiles nearest a point
    bool turned_in_slot(BuyHeld& h, int quarter); // turns what's held, where it is; false if it faces so already
    // Puts an object in another's slot, or (holder 0) takes it out of what
    // holds it, and has the scripts of both react: a counter shows its open
    // cabinet for a dishwasher, and a hole for a sink.
    void put_in_slot(int16_t id, int16_t holder, int slot);
    void update_holder(int16_t id);
    // What stands on or in an object, what stands on that...
    std::vector<size_t> things_on(size_t pickable) const;
    void move_lot_object(size_t pickable, const gfx::Mat4& local, int level);
    // Its direction for scripts (object data 1), from how it stands.
    void face_as_drawn(int16_t id);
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
    // Pool ladders and diving boards (build_mode.cpp): they stand on the tile
    // by a pool's edge, facing the water (a diving board over two tiles of it).
    static bool is_pool_part(const std::string& resource);
    bool pool_part_ok(const BuyHeld& h, std::string& why) const;
    // After an edit: the open lot's fence rails and posts, from its wall
    // graph's fence lines (build_mode.cpp).
    void rebuild_fences(const LotRecord& lot, LotLevels& levels, std::vector<gfx::ModelInstance>& contents, const gfx::Mat4& world);
    // After stairs are placed, moved or sold: the flights Sims climb follow,
    // and the floor over new steps is cut away (sync_openings calls it).
    void sync_stairs();
    // A straight staircase whose head is a foundation or deck's edge is a
    // short flight of the matching modular steps: whether the one `h` holds
    // would be, and the steps' model (one per staircase style).
    bool held_stairs_short(const BuyHeld& h) const;
    int short_stairs_model(const std::string& resource);
    std::unordered_map<std::string, int> m_short_stair_models;
    bool m_buy_mode = false;
    int m_buy_resume_speed = 1;
    bool m_buy_rotating = false;
    std::array<float, 2> m_buy_anchor{};
    std::array<float, 2> m_buy_cursor{}; // where on the floor the mouse last was, holding something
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
    // An object as the game makes one: its numbers before its Init runs.
    // What the game keeps about any Sim's object, however it came to be on the
    // lot: its own number (object data 11 and 19) and how many things it can hold (67).
    static void number_person(VmObject& o);
    // At least as many attributes and places for things as its definition says.
    void room_for_scripts(VmObject& o, const ObjectDefinition& def);
    // The object data one just made starts with.
    static void start_object_data(VmObject& o);
    VmObject new_vm_object(const ObjectDefinition& def, uint32_t guid, int16_t id);
    bool is_bought(int16_t object_id, int32_t lot) const;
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
    bool sell_object(size_t pickable, bool with_sound = true);
    void add_bought_vm_object(uint32_t guid, int16_t object_id);
    void remove_bought_vm_object(int16_t object_id);
    void restore_buy_changes(const LotRecord& lot);
    void rebuild_walk_map();
    void draw_purchase(const gfx::Mat4& vp, const gfx::Lighting& light, const gfx::LampGrid* lamps);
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
        bool job = false;    // the job of a Sim with one (a cashier): it stops for whatever else there is to do, then goes on
        bool animation_wait = false; // the thread waits for the Sim's animation to end
        double wait_left = 0;        // seconds left of a timed wait (ticks, idling, an object's animation)
        double elapsed = 0;          // seconds since it started
        double arrived = 0;          // `elapsed` when it last stopped walking somewhere
        double since_interrupted = 0;
        bool getting_out = false;    // after a script that left the Sim seated (or lying down): getting up
        double after_end = 0;        // seconds seated since its script ended
        bool routing = false;        // walking to (or turning at) a spot the script asked for
        bool no_route = false;       // the last spot the script asked for couldn't be reached
        // The get-in that seated the Sim (or laid it down), while it's there.
        std::optional<SimAntics::PlanStep> seated;
        // The last object half a script played alone (Animate Object on
        // the chair, then Animate Sim for the Sim's get-in), so the get-in
        // remembers the chair's part too and the get-out moves the chair back.
        std::optional<SimAntics::PlanStep> object_half;
        std::set<int16_t> working_on; // what its script made and runs the scripts of (count_uses)
        bool standing_to_route = false; // getting up first, then walking to the spot
        SimAntics::Plan plan;
        size_t step = 0;
        double time = 0; // seconds into the current step's animation
        std::shared_ptr<const Animation> animation; // the Sim's, this step
        bool looping = false; // the last step of a plan that was cut off repeats
        bool holding = false; // the last step ends in a pose to stay in (sitting, lying down)
        bool placed = false;
        bool mirrored = false; // the Sim's animation plays left for right
        // One played over the pose another left (start_sim_animation): the
        // bones it moves, and whether it plays left for right itself.
        std::unordered_set<std::string> layer_bones;
        bool layer_mirrored = false;
        // The side what plays now plays on: the layer's, when it plays over
        // another's pose.
        bool plays_mirrored() const { return layer_bones.empty() ? mirrored : layer_mirrored; }
        int16_t ik_object = 0; // the object the animation's hand targets may be keyed from
        int16_t ik_jig = 0;    // where its hand targets keyed from the IK object's jig are (SimAntics::PlanStep)
        int ik_jig_slot = -1;
        // Where the jig was when the animation started: it stays there, as
        // the thing reached for moves (a chess piece taken into the hand
        // would otherwise drag the hand's target along with the hand).
        mutable std::optional<gfx::Mat4> ik_jig_world; // (set as the pose is drawn)
        bool on_spot = false; // routed to a spot the object's model marks
        std::string animation_name; // the Sim's animation's (the lab shows it)
        int16_t animating = 0; // the object the Sim's current step is with (a chair it gets into), 0: the activity's
        gfx::Mat4 anchor;     // where the Sim's current animation is played from (its logical place when it started)
        // A social: the other Sim (its id on the lot), and, for a pair of
        // animations made together, the one place both are played from.
        uint16_t with_sim = 0;
        std::optional<gfx::Mat4> shared_anchor;
    };

    // Sims on the open lot that can be sent walking.
    struct Walker {
        size_t instance = 0; // in m_instances
        int model = -1;
        // Where the Sim is as the game sees it (lot space; yaw turns the
        // Sim's +Y, its front). Its animations are played from here: routing
        // and the scripts' Snap and Snap Into put it where an animation with
        // an object expects to start (a seat for a get-in, the routing slot
        // for a get-out), and an animation that turns the Sim round (getting
        // into a chair) turns it by the end.
        float x = 0, y = 0, z = 0, yaw = 0;
        int16_t seated_in = 0; // the object the Sim is snapped into (a seat, a bed), 0: none
        int seat_slot = 0;     // which of its container slots
        // How the Sim sits in a vehicle a script brought (a taxi's driver,
        // its passengers): played in its seat, once what the Sim's own
        // script played is over, and carried along as the vehicle moves.
        std::shared_ptr<const Animation> seat_pose;
        double seat_time = 0; // how long it has been doing that, in seconds
        float seat_turn = 0; // how far that pose is turned from the way the Sim faces
        std::optional<std::array<float, 3>> got_in_from; // where it stood (x, y, yaw) before it was snapped in
        float pending_turn = 0; // the turn the animation playing ends with (its heading offset), not yet taken
        int level = 0;
        uint16_t object_id = 0; // the Sim's id on the lot
        bool household = true;  // one of the lot's family, so it can be picked
        bool away = false;      // out of the world: made by a script and not yet placed
        // What scripts laid over whatever it does (Animate Overlay), lowest
        // priority first: how it holds what it carries (a plate held out
        // flat, for as long as it holds something), breathing at the table.
        struct Overlay {
            std::shared_ptr<const Animation> animation;
            std::string name; // lower case
            bool mirrored = false;
            bool loop = false;
            int priority = 0;
            bool carry = false;      // a way to hold something
            bool whole_body = false; // it moves the Sim's root too: played only over a finished pose
            double since = 0;        // when it was set (animation time): it plays on its own clock
        };
        std::vector<Overlay> overlays;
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
        int16_t pending_hidden = 0; // or an object not on show (pending_object SIZE_MAX)
        std::vector<int16_t> pending_args; // its action script's arguments
        std::optional<Activity> activity;
        // An interaction waiting for one it pushed (a trip, for the Sim to get in).
        std::optional<Activity> suspended;
        // The main script of the job it came onto the lot for (a
        // firefighter's), started once it's there; 0: none, or under way.
        uint16_t job_tree = 0;
        // What to do once the interaction being done has wound down.
        struct Queued {
            bool walk = false; // to a spot, else to an object
            size_t object = 0;
            std::string action;
            uint16_t tree = 0;
            std::vector<int16_t> args;
            int level = 0;
            float x = 0, y = 0;
            bool autonomous = false; // free will (or a script's) rather than the player's
            uint16_t sim = 0;        // a social with this Sim (its id on the lot), `action` naming it
            int16_t hidden = 0;      // on this object, which isn't on show (`object` unused)
            bool continuation = false; // what's going on now waits for it
            bool by_ladder = false;  // already went to the pool ladder for it
        };
        std::optional<Queued> queued;
        std::optional<Queued> swim; // the pool's own Swim, once a script had it do so
        // The rest of the action queue (action_queue.cpp): done in turn once
        // the Sim has nothing else to do.
        std::deque<Queued> later;
        bool autonomous = false; // what it's doing now was its own idea
        bool cancelling = false; // what it's doing now was cancelled: winding down
        uint16_t social_with = 0; // on its way to a social (`action`) with this Sim
    };
    // A Sim placed by a script: out of the world, or stood on the free tile
    // nearest what it's placed by, facing it.
    bool place_walker(Walker& w, SimAntics::Put how, int16_t ref);
    LotWalkMap m_walk_map;
    std::vector<Walker> m_walkers;
    static constexpr size_t kBroughtSims = 16; // room kept for Sims scripts bring onto the lot
    int m_selected_sim = -1; // index into m_walkers
    void set_up_walkers(const LotRecord& lot);
    void move_walkers(double dt);
    void place_walker(const Walker& w);
    void select_sim(int index);
    // The Sim under the cursor (an index in m_walkers), or -1.
    int walker_at(float nx, float ny) const;
    void hover_sim(int index);
    // Socials (socials.cpp): the pie menu for another Sim, walking up to
    // it, and doing the social once there.
    bool open_social_menu(int other, float nx, float ny);
    void approach_sim(Walker& w, uint16_t other, const std::string& name);
    // An interaction marked to run at once is run on the spot: true.
    bool run_at_once(Walker& w, size_t object, const std::string& action, uint16_t tree, const std::vector<int16_t>& args);
    void start_social(Walker& w);
    // Whether the game would offer a social, if that can be told.
    std::optional<bool> social_check(const std::string& name, const Walker& w, const Walker& other);
    std::optional<bool> m_social_answer; // a sweep's: the next social is accepted or rejected
    void adjust_motive(Walker& w, size_t motive, float change);
    Walker* walker_by_id(uint16_t id);
    // The taxi the Sim is to get out of isn't on the road yet (it sets off a
    // few ticks after it's made): its Get Out, which waits for a car that moves
    // to stop, isn't for now.
    bool taxi_to_come(const Walker& w) const;
    char walker_age(const Walker& w) const;
    uint32_t walker_guid(const Walker& w) const;
    Relationship* relationship(uint32_t from, uint32_t to, bool create);
    std::set<std::pair<uint32_t, uint32_t>> m_kissed; // pairs of Sims (GUIDs) who have kissed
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
    // The action queue (action_queue.cpp). A Sim given something to do while
    // busy adds it to its queue; what it's doing winds down at its next
    // chance (an idle, the end of a loop) and the queue is done in turn.
    void queue_action(Walker& w, Walker::Queued action);
    bool busy(const Walker& w) const;
    void start_queued(Walker& w, Walker::Queued action);
    // Asks what the Sim is doing to wind down because something waits.
    void wind_down(Walker& w);
    // Starts the next queued action of each Sim that's free; once a frame.
    void run_action_queues();
    void count_uses();
    // Cancels the picked Sim's queued action `index` (0: what it's doing now).
    void cancel_action(size_t index);
    std::vector<HudInfo::Action> action_queue(const Walker& w) const;
    // A Sim left seated (or lying down) by its script gets up: the get-in's
    // way back. False when there's no such animation.
    // How a Sim its script snapped into a seat without a get-in would have
    // got into it from the front, for getting up again the same way.
    std::optional<SimAntics::PlanStep> sat_down(const Walker& w);
    bool get_up(Walker& w);
    void walk_to(Walker& w, int level, float x, float y);
    // Whether a Sim is in a pool's water; how it gets along there (its
    // stroke) or on its feet, and how fast.
    bool swimming(const Walker& w) const;
    static const std::shared_ptr<const Animation>& gait(const AnimatedSim& sim, bool swimming) { return swimming && sim.swim ? sim.swim : sim.walk; }
    static constexpr int16_t kPoolRoom = 511; // what scripts take a pool's room number for: past any room's on the ground
    static constexpr float kSwimSpeed = 0.9f; // tiles a second
    float standing_height(int level, float x, float y) const; // of the floor, or in a pool of a swimmer's feet
    // A Sim told to do something out of the pool while in it (or the other
    // way round) goes by the ladder first; `then` waits its turn. False when
    // there's none.
    bool go_by_ladder(Walker& w, Walker::Queued then);
    bool across_water(const Walker& w, const Walker::Queued& action) const;
    static bool is_pool_ladder(std::string_view model);
    // Takes up what a live interaction's script waits for now.
    void follow_script(Walker& w);
    // Sends a Sim to the routing slot a script asked for, by its object:
    // true when it has somewhere to walk (or turn), false when it's there.
    bool route_to_slot(Walker& w, const SimAntics::Wait& wait);
    // Cancelled, and not in a part its script marked "non-interruptible"
    // (person data 71): routes fail, as the game's do. A script that winds
    // down (puts a cup away) sets that mark, so its own routes still walk.
    bool stops_routing(const Walker& w) const;
    // Plays an animation a script asked for; false when it takes no time.
    // The animation a Sim of its age plays for the one a script names, and
    // whether left for right.
    std::pair<std::string, bool> played_by(const Walker& w, const std::string& name, bool mirrored);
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
    std::string m_event_pose; // the pose the event gives what it snaps ("o2a-espresso-Cup-carry")
    std::set<int16_t> m_script_held_posed; // held objects posed that way, to undo when put down
    // The pose each held object was given and whether mirrored, to pose it
    // again if its look changes in the hand.
    std::unordered_map<int16_t, std::pair<std::string, bool>> m_script_held_pose;
    // The graphic (object data 0) each object scripts made was last shown with.
    std::unordered_map<int16_t, int16_t> m_script_graphic;
    // Shows each object scripts made with the model its graphic picks, as
    // scripts change it (a chess piece is made, then told it's a rook).
    void update_script_graphics();
    // The material scripts gave each object they made (Change Material):
    // each mesh group's (lowercase, empty for all) material's name.
    std::unordered_map<int16_t, Materials> m_script_material;
    // Shows an object scripts made in the material they gave it, if any.
    void apply_script_material(int16_t id);
    // Shows an object (by its offset in the lot's contents) with a material
    // on a group of its meshes, besides what it already wears.
    void wear_material(int32_t lot, const Pickable& p, const std::string& part, const std::string& material);
    // The lot's own objects scripts changed the materials of: the model each
    // had before, by lot and offset (as m_animated_objects).
    std::unordered_map<uint64_t, int> m_looks_before;
    // Runs the script events of the animation a Sim's script waits on,
    // between two times (seconds) of it.
    void run_script_events(Walker& w, const Animation& animation, double from, double to);
    // Moves held objects to their holder's bones, as the Sim is posed.
    void place_held_objects(const Walker& w, const SimSkeleton& skeleton, const std::vector<SimTransform>& pose);
    // A Sim's held rig (a model with bones and nothing to draw: the juggling
    // rig): what's in its slots, moved each frame by the rig's half of the
    // Sim's animation ("o2a-playful-juggle-loopBasic" beside
    // "a-playful-juggle-loopBasic"), as Create a Sim shows its juggling.
    void place_rig_contents(const Walker& w, int16_t rig);
    // The skeleton of an object's model when it is such a rig; null if not.
    const SimSkeleton* rig_skeleton(const VmObject& o);
    std::unordered_map<uint32_t, std::optional<SimSkeleton>> m_rig_skeletons; // by private group
    // Moves what sits in an object's slots (food on a platter) along with it,
    // the object now at `local` (in the lot's space).
    void place_contents(int16_t id, const gfx::Mat4& local, int level, bool held = false, int depth = 0);
    // Parts of multi-tile objects the lot didn't save, made up for scripts: the saved part each goes with.
    std::unordered_map<int16_t, int16_t> m_virtual_parts;
    std::map<int16_t, int16_t> m_drawn_parts; // parts set up afresh, by the drawn one each belongs to
    std::vector<int16_t> m_used_objects; // whose use count (object data 62) was last set above 0
    bool place_script_object(int16_t id, SimAntics::Put how, int16_t ref, int slot = 0);
    // Shows (or moves) a script's object at `local` on `level`.
    // `shadows`: its drop shadow, only on the floor. On a table or a counter
    // (and in a hand, place_held_objects) the shadow, pulled toward the
    // camera to lie over the floor, was drawn over the object itself (a
    // plate's middle went dark).
    bool show_script_object_at(int16_t id, const gfx::Mat4& local, int level, bool shadows = true);
    void hide_script_object(int16_t id);
    // And what's on it (the cereal left in a bowl put away to be washed
    // stayed in the sink's water); shown again as it's put somewhere.
    void hide_with_contents(int16_t id, int depth = 0);
    void forget_script_objects();
    // A lot object a script moves (a newspaper picked up, a cup left out):
    // from then on it's moved like the objects scripts make. False if it
    // isn't one that can be (a Sim, part of a multi-tile object, not drawn).
    bool adopt_lot_object(int16_t id);
    // Lot objects scripts took over: where each was, to put back when the
    // lot's script objects are forgotten.
    struct AdoptedObject {
        gfx::Mat4 local;
        int level = 0;
    };
    std::unordered_map<int16_t, AdoptedObject> m_adopted;
    // The model an object's definition shows (its first model name), if it's one to draw.
    std::string script_object_model(const VmObject& o);
    int16_t m_next_script_object = 32000;
    const Pickable* pickable_of(int16_t object_id) const;
    // What an object's pie menu can offer, before its checks.
    int16_t m_bought_tile = 0; // being set up: the tile of a bigger object that stands for it
    std::vector<MenuEntry> menu_of(const Pickable& p, char age);
    // The drawn object a part of a multi-tile object is shown by: the part
    // itself, else a drawn part of the same object (the far end of a dining
    // table isn't drawn; the near end's model has both ends' slots), with
    // how many tiles along that part's own axes the asked-for part is.
    struct DrawnPart {
        const Pickable* pickable = nullptr;
        int dx = 0, dy = 0;
    };
    std::optional<DrawnPart> drawn_part(int16_t object_id, int32_t lot);
    // Where a container slot of an object is on the lot (its model's bone
    // for the slot, else the object's own place); nullopt if it isn't on show.
    std::optional<std::array<float, 2>> slot_place(int16_t object, int slot);
    // A slot's place and facing on the lot (x, y, yaw), as the object is posed now.
    std::optional<std::array<float, 3>> slot_seat(int16_t object, int slot);
    // Snap Into: the Sim's logical place moves into `object`'s container
    // slot (its seat), keeping the way it faces; false if it can't.
    bool snap_into(Walker& w, int16_t object, int slot);
    // Sims sitting in a vehicle go where their seats go.
    void lay_over(Walker& w, std::shared_ptr<const Animation> anim, const std::string& name, bool mirrored, bool loop, int priority);
    void end_overlays(); // those that play once and are through
    void leave_seat(Walker& w); // out of the seat it was snapped into, for the scripts too
    void ride_along(double dt);
    // Takes the turn the Sim's last animation ended with into its heading.
    void settle_heading(Walker& w);
    // The spots a routing slot of an object puts a Sim (the bones its
    // model marks, its offset, or round it at its distance), each with the
    // way to face there; `marked` says whether they are the model's bones.
    struct SlotSpot {
        float x = 0, y = 0;
        std::optional<float> yaw;
        int index = -1; // which of the slot's marked spots (its bones), -1: not one
    };
    std::vector<SlotSpot> slot_spots(const Pickable& p, const BehaviorLibrary::RoutingSlot& slot, bool* marked = nullptr);
    // Records the routing slot (and spot) a Sim goes to, where scripts read it.
    void note_route_slot(const Walker& w, int slot, int index);
    // Where on `holder` (whose model is `resource`) its slot `k` puts things,
    // from the model's own bone; identity for a slot with no bone.
    std::optional<gfx::Mat4> container_slot(const VmObject& holder, const std::string& resource, size_t k);
    // The same where the object shown as `p` has it now, as it's animated.
    std::optional<gfx::Mat4> posed_container_slot(const VmObject& holder, const Pickable& p, int slot);
    // The bone of an object's container slot (container_slot_bone), read
    // from its SLOT and bone names once: the lab marks a chess board's
    // slots every frame, and reading them each time cost 50 ms a frame.
    std::optional<std::string> slot_bone(const ObjectDefinition& def, int slot);
    // How far apart in id two parts of one multi-tile object can be: the
    // number of definitions in its part set (a group's definitions sharing
    // field 10). Two single beds of the same kind 15 ids apart were taken
    // for parts of one bed, so the second got no script state and Sleep on
    // it did nothing.
    // Of a kind the lot has only one of, any number: its parts belong
    // together however far apart (the Pleasants' pool ladder has 256, 262,
    // 277 and 282, and Get In found nothing to climb).
    int part_span(uint32_t group, uint16_t part_set);
    std::set<std::pair<uint32_t, uint16_t>> m_lone_sets;
    std::unordered_map<int16_t, int16_t> m_wholes; // the open lot's multi-tile parts, each with its whole's lowest id
    std::map<std::pair<uint32_t, uint16_t>, int> m_part_spans;
    // The GUID of the whole of a multi-tile object, which no tile of it has (0: none).
    uint32_t master_guid(uint32_t group, uint16_t part_set) const;
    mutable std::map<std::pair<uint32_t, uint16_t>, uint32_t> m_master_guids;
    // Where script objects with nothing to draw were put (the marker a
    // script drops a book by): where() finds them there.
    std::unordered_map<int16_t, SimAntics::Place> m_script_places;
    // The bone each effect scripts started was asked for at, by its key.
    std::unordered_map<std::string, std::string> m_effect_bones;
    // The open lot's rooms, per level (lot_edit::tile_rooms), worked out
    // when a script first asks which room something is in, and again
    // after build mode changes the walls.
    struct RoomTiles {
        int width = 0, height = 0;
        std::vector<int> rooms;
    };
    int32_t m_room_lot = -1;
    std::map<int, RoomTiles> m_room_tiles;
    // The room at a place (0 outdoors), numbered across the lot's levels.
    std::optional<int16_t> room_at_place(const SimAntics::Place& at);
    // The rooms of one level of the open lot (null with no lot open).
    const RoomTiles* room_tiles(int level);
    std::map<std::tuple<uint32_t, uint32_t, int>, std::optional<std::string>> m_slot_bones;
    // The last object skeleton slot_seat posed (its slots asked for one
    // after another in a frame), by object, animation, time and side.
    struct SlotPose {
        uint64_t key = 0;
        const Animation* animation = nullptr;
        double time = -1;
        bool mirrored = false;
        std::vector<SimTransform> world;
    } m_slot_pose;
    // Where the Sim's root is now (lot-world space), its animation's pose included.
    gfx::Mat4 sim_root_world(const Walker& w) const;
    // Where to play the Sim's next animation from, so it starts where the
    // Sim is (call before the activity's animation is changed).
    // Starts the Sim's animation for a step: placed (place_animation), or,
    // for one that moves only part of the body, over the last one's pose.
    void start_sim_animation(Walker& w, std::shared_ptr<const Animation> next, const std::string& name, bool mirrored = false,
        int16_t ik_object = 0, int16_t ik_jig = 0, int ik_jig_slot = -1);
    // Where a node of an object's model is in a Sim's animation's space
    // (`anchor`: where the animation is played from), by the node name's hash.
    // A hash no node of the model has is the game's IK jig: the animation's
    // own axes, moved to the jig object's slot (`jig`, `jig_slot`; with no
    // jig object, the IK object's root).
    std::optional<SimTransform> object_node(int16_t object, uint32_t node_hash, const gfx::Mat4& anchor, bool mirrored, int16_t jig = 0,
        int jig_slot = -1, std::optional<gfx::Mat4>* jig_world = nullptr);
    // `root_before`: where the last animation left the Sim's root (world),
    // when this one follows it with no walk between; it starts there.
    // How far round an animation turns the Sim as it starts and ends, if it
    // starts where the Sim stands but facing the other way.
    std::optional<std::array<float, 2>> turned_round(const Walker& w, const Animation& animation, bool as_mirrored) const;
    gfx::Mat4 place_animation(Walker& w, const Animation& next, const std::string& name, const gfx::Mat4* root_before = nullptr);
    void advance_activities(double dt, double game_hours = 0);
    // A plan from the object's own animation list (STR# 0x81) by the
    // interaction's name: its get-in or start, then its loop. Empty if none fit.
    SimAntics::Plan animation_list_plan(const VmObject& object, const std::string& resource, const std::string& interaction);
    // Groups with an adult animation list (STR# 0x81), found on first use.
    std::vector<std::pair<uint32_t, std::vector<std::string>>> m_animation_lists; // lowercase names by group
    bool m_animation_list_groups_found = false;
    const std::vector<std::pair<uint32_t, std::vector<std::string>>>& animation_lists();
    std::vector<std::string> text_list(uint32_t group, uint16_t table); // a whole STR#
    // Swaps a plan's get-ins for the object's ones made for where the Sim
    // stands (each starts at one of the object's routing slots, played from
    // its seat turned the way the Sim faces), as the game picks them.
    // `object`: the one gotten into when a step doesn't say.
    void match_get_in(const Walker& w, SimAntics::Plan& plan, int16_t object);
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
        bool mirrored = false; // played left for right
        bool backwards = false; // played from its end to its start
        std::string name;      // the animation's
        // How far into the animation it shows, in seconds.
        double shown() const
        {
            const double length = animation ? animation->seconds() : 0;
            const double t = loop && length > 0 ? std::fmod(time, length) : std::min(time, length);
            return backwards ? length - t : t;
        }
        // A script's overlay (Animate Overlay on an object), over whatever
        // it plays, and the two together as played.
        std::shared_ptr<const Animation> overlay, played;
        // Each mesh's morphs as the animations before this one left them:
        // what one leaves alone stays (a pastry eaten up is still gone when
        // it's then put straight on its plate).
        std::vector<std::vector<float>> shape;
    };
    std::unordered_map<uint64_t, AnimatedObject> m_animated_objects; // by lot id << 32 | offset
    // Starts an object (by its offset in the open lot's contents) playing an
    // animation; false when the object can't move that way.
    bool play_object_animation(size_t offset, const std::string& resource, const std::string& animation, bool loop = false, bool mirrored = false, bool backwards = false);
    bool start_object_animation(size_t offset, const std::string& resource, const std::string& animation, bool loop, bool mirrored, bool backwards);
    // Lays a script's overlay over what a script object plays (none: takes it off).
    void overlay_script_object(int16_t id, const std::string& animation);
    // Which object an object animation is for: the one named when the
    // animation moves its skeleton, else one the Sim holds that it does move
    // (putting a bag into a trash can moves the bag, not the can).
    const Pickable* animated_object(const Pickable* named, const std::string& animation, const Walker& w);
    // An object model's skeleton name (its root node), "" if it has none.
    const std::string& skeleton_name(const std::string& resource);
    std::unordered_map<std::string, std::string> m_skeleton_names;
    void reset_object_pose(size_t offset, bool keep_shape = false);
    static void hold_shape(AnimatedObject& a); // as what it plays has it now

    // A household's lot as it was left (lot_state.cpp), to go on from there
    // when it's opened again: the game keeps a lot by saving it, genie for
    // as long as it runs. What's drawn of it stays in the lot's contents.
    struct LotState {
        std::unordered_map<int16_t, VmObject> objects;
        SimAntics::LotRun run;
        size_t contents_start = 0; // where the lot's contents were among the instances
        std::vector<Walker> walkers;
        int selected_sim = -1;
        std::optional<int64_t> funds;
        std::unordered_set<int16_t> script_objects;
        int32_t script_lot = 0;
        std::unordered_map<int16_t, size_t> script_pickables;
        std::unordered_map<int16_t, int16_t> script_held;
        std::unordered_map<int16_t, std::string> script_held_bone;
        std::set<int16_t> script_held_posed;
        std::unordered_map<int16_t, std::pair<std::string, bool>> script_held_pose;
        std::unordered_map<int16_t, int16_t> script_graphic;
        std::unordered_map<int16_t, Materials> script_material;
        std::unordered_map<uint64_t, int> looks_before;
        std::unordered_map<int16_t, int16_t> virtual_parts;
        std::vector<int16_t> used_objects;
        std::unordered_map<int16_t, AdoptedObject> adopted;
        std::unordered_map<int16_t, SimAntics::Place> script_places;
        std::unordered_map<std::string, std::string> effect_bones;
        std::shared_ptr<HoodEffects> effects;
        std::vector<Arrival> arrivals;
        std::vector<std::string> sounds; // that were playing, as m_script_voices names them
    };
    std::unordered_map<int32_t, LotState> m_lot_states;
    void swap_lot_state(LotState& s); // the open lot's for `s`, all but its Sims
    void keep_lot_state();            // before the open lot closes
    void restore_lot_state(const LotRecord& lot);
    void rename_lot_effects(const std::function<std::string(const std::string&)>& rename); // their keys

    // The animation lab's state and records (animation_lab.cpp).
    std::optional<LabRequest> m_lab_request; // waiting for the lot and its Sims
    int m_lab_wait = 0;
    std::deque<std::string> m_lab_then; // the lab's next requests ("object:Interaction"), in turn
    int m_lab_sim = -1;                 // the lab's Sim, once chosen
    int m_lab_idle = 0;                 // frames it has had nothing to do
    bool m_lab_shown = false, m_lab_paused = false, m_lab_slow = false;
    bool m_lab_follow = false;             // keep the lab's Sim's floor in view
    int m_lab_steps = 0;                   // frames to step while paused
    std::vector<std::string> m_lab_events; // the latest, newest last
    std::string m_lab_cancel_on;           // --lab-cancel: the animation that cancels the interaction
    double m_lab_cancel_delay = 0;         // how long after it starts
    double m_lab_cancel_left = -1;         // counting down to the cancel; < 0: not yet
    std::ofstream m_lab_log;
    gfx::Mat4 m_lab_vp; // the last frame's view and projection
    void lab_update();
    double lab_time_step(double sim_dt);
    bool lab_key(uint32_t key); // an SDL keycode
    void lab_note(const std::string& kind, const std::string& json_fields, const std::string& text);
    // The interaction sweep's state (interaction_sweep.cpp).
    struct SweepItem {
        size_t pick = 0; // in the lot's pickables
        std::string object, interaction;
        uint16_t tree = 0;
        std::vector<int16_t> args;
        uint16_t with = 0; // the Sim a social is with
        bool immediate = false;
        bool accepted = true;
    };
    struct Sweep {
        std::filesystem::path path;
        std::ofstream out;
        std::vector<SweepItem> items;
        size_t next = 0;
        size_t bought_first = 0; // the first item of the object bought
        int listed = 0;          // how often its menu was read
        int sim = -1;
        char age = 'a'; // whose turn it is, as SimRig has it
        bool over_socials = false;
        enum class Phase { Settling, Buying, Bought, Listing, Starting, Running } phase = Phase::Settling;
        double clock = 0, started = 0, cancelled_at = 0, settled_at = 0, idle = 0;
        bool began = false, cancelled = false, was_settled = false, reset = false;
        float home_x = 0, home_y = 0, home_yaw = 0; // where the Sim starts, to go back to when stuck
        int home_level = 0;
        int animations = 0;
        std::vector<std::string> activities, reasons;       // the current interaction's scripts, and what they took to succeed
        std::map<std::string, int> item_gaps;               // the current interaction's
        std::map<std::string, int> check_gaps, background;  // the pie menus' checks', and other objects' meanwhile
        std::map<std::string, std::set<size_t>> by_gap;     // the interactions each gap showed up in
        std::map<std::string, int> gap_hits, outcomes;
        std::vector<std::pair<size_t, std::string>> results;
        int not_offered = 0, undecided = 0;
        // What looked wrong (catalog_sweep.cpp), by kind: the current
        // interaction's, and the interactions each kind showed up in.
        std::map<std::string, std::set<std::string>> findings;
        std::map<std::string, std::map<size_t, std::string>> by_finding;
        std::set<int16_t> made_before, lot_made; // script-made objects before the interaction, and on the lot from the start
        int part = 1, parts = 1;
        std::string only;
        // Over the catalog: what there is to buy, and where the one bought is
        // in the lot's pickables.
        bool over_catalog = false;
        std::vector<BuyItem> catalog;
        size_t catalog_next = 0;
        double bought_at = 0;
        std::optional<size_t> bought;
        std::vector<std::pair<std::string, std::string>> not_placed;
    };
    std::unique_ptr<Sweep> m_sweep;
    bool m_sweep_done = false;
    void sweep_update(double dt);
    void sweep_list();
    void sweep_list_socials();
    // The camera close to a place on the lot, walls down.
    void look_closely_at(int level, const gfx::Vec3& lot_point);
    bool sweep_picks(const Walker& w) const; // the family's, of the age asked for
    void sweep_finish_item();
    // Whether an overlay that moves the whole Sim keeps it where the pose under it left it.
    void sweep_check_laid_over(const SimSkeleton& skeleton, const Animation& base, bool mirrored, const std::vector<SimTransform>& pose, const std::string& name);
    void sweep_note(const std::string& kind, const std::string& detail);
    void sweep_heard(std::string_view message);
    void sweep_begin_checks();
    void sweep_end_checks();
    void sweep_buy_next();
    bool sweep_place(std::string& why);
    void sweep_sell();
    std::vector<std::string> effects_on_nothing() const; // effects playing on what is no longer there
    void sweep_write_summary();
    void sweep_activity_ended(const Walker& w, const Activity& a, const std::string& how, int animations, int assumed,
        const std::vector<std::string>& reasons);
    // An interaction a Sim starts (the player's or the lab's), with what to
    // pass --lab to run it again.
    void lab_interaction_started(const Walker& w, const Pickable& p, const std::string& action);
    void lab_animation_started(const Walker& w, const std::string& name, const gfx::Mat4& root_before, bool layered);
    void lab_snapped(const Walker& w, int16_t object, int slot, float from_x, float from_y, float from_yaw);
    void lab_object_animation(size_t offset, const std::string& resource, const std::string& name, bool played, bool loop, bool mirrored);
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
    // Arches are listed with doors ("door..."), but have no door: Sims walk
    // through without one opening or its sound. Read from the catalog once.
    bool is_archway(const std::string& resource);
    std::optional<std::unordered_set<std::string>> m_archway_models;
    SoundPlayer m_sound_player;
    // Plays the sound events of `animation` between two times (seconds; a
    // smaller `to` means it looped), heard from `where` (an instance's world position).
    // `instance`: what it plays on, for its effect events (SIZE_MAX: none).
    void play_events(const Animation& animation, double from, double to, const gfx::Mat4& where, size_t instance = SIZE_MAX);
    // How loud and where (pan) a sound at a place (view space) is heard; false when out of earshot.
    bool heard_at(const gfx::Mat4& where, float& volume, float& pan) const;
    ScriptSounds m_script_sounds;
    Broadcasts m_broadcasts;
    // Where a Sim or lot object is drawn, by its object id.
    std::optional<size_t> instance_of(int16_t object);
    // Each frame: ends objects' own loops with their animations, and has
    // what plays heard from where its object is now.
    void follow_sounds();
    void silence_object(int16_t object); // it's gone: whatever it had playing stops
    static constexpr float kFaintest = 0.02f; // a loop too far off to hear, kept going
    struct LoopVoice {
        int voice = 0;
        size_t offset = 0; // the object, by its place in the lot's contents
    };
    std::unordered_map<std::string, LoopVoice> m_loop_voices; // loops objects' animations started, named as m_script_voices names them
    std::unordered_set<int> m_placed_voices; // those heard from a place on the lot
    std::unordered_map<std::string, int> m_script_voices; // "<object id>:<sound>": its voice
    // A script's sound on an object started (again, unless it still plays) or stopped.
    void script_sound(int16_t object, bool start, const std::string& name, int16_t by = 0);
    // A Sim's voice: the game's "vox_..." sounds come in one for each age,
    // gender and voice ("vox_..A_afb"; children "_ca", toddlers "_p", babies
    // "_b"); other names are left as they are.
    std::string voiced(const std::string& sound, uint16_t object_id) const;
    // A Sim's level (0 to 10) in the skill the object it's using trains (a
    // piano's Creativity), or -1: a piano plays the piece for it.
    int skill_level_at_object(int16_t sim) const;
    void stop_script_sounds();
    // A click in the lot view: picks a Sim, or sends the picked one to the
    // clicked spot. False when the click did neither.
    bool click_in_lot(float nx, float ny);

    // Live mode: the time of day (running while a lot is open), the light it
    // gives, and lamps that light up at night.
    GameClock m_clock;
    gfx::Lighting m_lighting;
    // Where each model's lamp glows are, in its own space (by renderer model
    // id); models without any are absent.
    std::unordered_map<int, std::vector<gfx::PointLight>> m_glow_points;
    void note_glows(int id, const Model& model);
    // Mirrors (lot_mirrors.cpp): each mirror model's glass, by renderer model
    // id, in the model's own space: its triangles (xyz per corner), middle,
    // facing (either way) and bounds (min xyz, max xyz).
    struct MirrorGlass {
        std::vector<float> triangles;
        gfx::Vec3 center, normal;
        std::array<float, 6> bounds{};
    };
    std::unordered_map<int, MirrorGlass> m_mirror_glass;
    void note_mirror(int id, const Model& model);
    // The picture a mirror's reflection is drawn in (one, reused by each mirror).
    struct LotMirrorPass {
        unsigned framebuffer = 0, color = 0, depth = 0, program = 0, vao = 0, vbo = 0;
        int width = 0, height = 0;
        bool failed = false;
    } m_lot_mirror;
    bool m_reflections = true;
    bool prepare_lot_mirror(int width, int height);
    void release_lot_mirror();
    // The mosaic over what a Sim's scripts say to hide (privacy_mosaic.cpp),
    // over the scene as drawn so far.
    struct MosaicPass {
        unsigned program = 0, vao = 0, scene = 0;
        int width = 0, height = 0;
        bool failed = false;
    } m_mosaic;
    bool prepare_mosaic(int width, int height);
    void release_mosaic();
    void draw_mosaics(const gfx::Mat4& vp, int width, int height);
    // Draws the open lot's mirrors (those in view, nearest first) with what
    // they reflect, over their glass. After the scene, before water.
    void draw_lot_mirrors(const gfx::Mat4& vp, int width, int height, const gfx::LampGrid* lamps);
    // Every lamp lit at night (none by day): the neighborhood's own (street
    // lamps), the open lot's and those of lots drawn in full. Scene space.
    std::vector<gfx::PointLight> scene_lamps() const;
    // Lights scripts have changed, by object: how bright, and where that's going.
    struct ScriptLight {
        float level = 0, goal = 0, per_second = 0;
    };
    std::unordered_map<int16_t, ScriptLight> m_script_lights;
    void update_script_lights(double dt);
    gfx::LampGrid m_lamp_grid; // those, for the renderers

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
    // Sims who moved in from the bin, by lot: where they are among the lot's contents (see lot_residents.cpp).
    std::unordered_map<int32_t, std::vector<size_t>> m_lot_residents;
    // Each moved-in Sim as it came, by lot and its place in the lot's contents.
    std::unordered_map<int32_t, std::unordered_map<size_t, MovingSim>> m_resident_sims;
    // A new Sim's stand-in for a character file, and its head shot.
    std::filesystem::path resident_key(const Walker& w) const;
    const MovingSim* resident_sim(const Walker& w) const;
    // A Sim's model, animated from its rig: added once by `key`.
    int add_sim_model(const std::string& key, const Model& model, SimRig rig);
    std::vector<gfx::ModelInstance> m_lot_plumbobs;
    // Placing a new empty lot (lot_placement.cpp).
    struct CreatedLot {
        int32_t id = 0;
        std::string name;
        bool community = false;
        int a = 0, b = 0; // its size, as the bin names it
        LotSite site;
    };
    std::optional<EmptyLotShape> m_placing;  // the lot being carried
    std::pair<int, int> m_placing_size{};    // as the bin names it
    LotSite m_lot_site;                      // where it would go now
    bool m_site_known = false;               // the mouse is over the ground
    bool m_site_held = false;                // clicked down: waiting for its name
    std::pair<float, float> m_site_mouse{-1, -1};
    std::function<void()> m_lot_placed;
    std::map<std::tuple<int, int, bool>, int> m_lot_ghost_models; // by size and whether it can go (model id + 1)
    std::vector<gfx::ModelInstance> m_lot_ghost;
    // The neighborhood's decorations (its own, then those put down), and the
    // changes made to them this session, by neighborhood folder.
    struct HoodDecoration {
        uint32_t guid = 0;
        float x = 0, y = 0, z = 0, rotation = 0; // rotation in degrees about up
        size_t instance = SIZE_MAX;               // in m_instances (SIZE_MAX: no model)
        bool removed = false;
    };
    struct DecorationEdit {
        enum Kind { Add, Remove, Move } kind = Add;
        size_t index = 0; // the decoration, in m_hood_decos
        HoodDecoration before, after;
    };
    std::vector<HoodDecoration> m_hood_decos;
    std::map<std::filesystem::path, std::vector<DecorationEdit>> m_deco_edits, m_deco_undone;
    std::vector<DecorationItem> m_deco_items; // every kind, hidden ones too
    DecorationTool m_deco_tool = DecorationTool::None;
    uint32_t m_deco_guid = 0;        // the kind being put down
    size_t m_deco_moving = SIZE_MAX; // the decoration the hand holds
    size_t m_deco_hover = SIZE_MAX;  // the one the hand or eyedropper is over
    float m_deco_rotation = 0;
    bool m_deco_hidden = false;
    std::pair<float, float> m_deco_mouse{-1.0f, -1.0f};
    float m_deco_x = 0, m_deco_y = 0;
    bool m_deco_spot = false, m_deco_ok = false;
    std::vector<gfx::ModelInstance> m_deco_ghost;
    const DecorationItem* deco_item(uint32_t guid);
    bool decoration_event(const SDL_Event& ev);
    void update_decoration_spot();
    void decoration_click();
    size_t decoration_at(float nx, float ny) const;
    void set_decoration_hover(size_t index);
    void apply_decoration_edit(const DecorationEdit& e, bool forward);
    // Swarm effects (hood_effects.cpp): what Effects decorations play
    // (clouds, rainbows, boats, surf, flower beds), started and stopped as
    // they're put down, moved and taken away.
    std::shared_ptr<HoodEffects> m_hood_fx;
    void update_hood_effects(double dt);
    void draw_hood_effects(const gfx::Mat4& vp, bool particles);
    void draw_effects(HoodEffects& fx, const gfx::Mat4& vp, bool particles, bool on_ground);
    std::shared_ptr<const EffectsDirectory> effects_directory();
    std::shared_ptr<const EffectsDirectory> m_fx_directory;
    bool m_fx_tried = false;
    // The open lot's effects (hood_effects.cpp): started and stopped by
    // animations' effect events and scripts' Effect steps, under a key
    // ("<instance>:<effect>"; "<instance>:*" stops all on one thing).
    std::shared_ptr<HoodEffects> m_lot_fx;
    HoodEffects* lot_effects();
    void start_lot_effect(const std::string& key, const std::string& name, const gfx::Mat4& view_world, const SimAntics::EffectShow& show = {});
    void stop_lot_effect(const std::string& key, bool softly);
    void update_lot_effects(double dt);
    void draw_lot_effects(const gfx::Mat4& vp, bool particles);
    // An animation's effect events between two times (seconds), on the
    // instance it plays on: at the bone they name.
    void play_effect_events(const Animation& animation, double from, double to, size_t instance);
    // Where a bone of what an instance shows is (view space): a Sim's, as
    // it was last posed; an object's, as its model has it. The instance
    // itself when there's no such bone.
    gfx::Mat4 bone_world(size_t instance, const std::string& bone);
    // The model of a lot object's instance; null for others.
    std::shared_ptr<const Model> lot_model(size_t instance);
    // The slot a lot object's model puts an effect at (its "EffectsList":
    // a fireplace's flames in its firebox); empty if it names none.
    std::string effect_slot(size_t instance, const std::string& effect);
    // Where an effect a script starts goes: the bone it names, or that slot.
    std::string effect_place(size_t instance, const std::string& effect, const std::string& bone);
    // Stops an effect ("<instance>:<effect>") at every bone it plays at.
    void stop_named_effect(const std::string& key, bool softly);
    // The model to show for a decoration under the mouse: an effect's
    // marker (its own meshes are left out where it's placed).
    int decoration_ghost_model(const std::string& cres_name);
    void do_decoration_edit(DecorationEdit e);
    void restore_decoration_edits();
    bool on_lot_footprint(float x, float y) const;
    LotSiteMap m_site_map;                   // the neighborhood's ground, streets and lots, by cell
    NeighborhoodTerrain m_site_terrain;      // its ground, levelled under new lots
    bool m_terrain_dirty = false;
    std::vector<RoadDecoration> m_site_roads; // its streets, laid again over new lots
    size_t m_roads_instance = SIZE_MAX;      // the streets' model among m_instances
    size_t m_decorations_end = 0;            // trees, props and bridges come before it in m_instances
    std::filesystem::path m_hood_folder;
    std::map<std::filesystem::path, std::vector<CreatedLot>> m_created_lots; // this session's, by neighborhood folder
    void index_lot_sites(const NeighborhoodTerrain& terrain, const std::vector<RoadDecoration>& roads);
    void fit_new_lot_ground(int32_t lot, LotGround& ground) const;
    const LotRecord* lot_at_point(int x, int y, const LotSite& s) const;
    void meet_neighbor_lots(LotSite& s) const;
    bool ground_under(float nx, float ny, float& gx, float& gy) const;
    void update_lot_site(float nx, float ny);
    void show_lot_site();
    void place_lot_click();
    bool add_created_lot(const CreatedLot& lot, bool relay = true);
    void level_ground_for(const LotSite& site);
    void relay_roads();
    void restore_created_lots();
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
    std::function<void()> m_busy;
    mutable std::chrono::steady_clock::time_point m_busy_last{};
    // Gives the busy handler a turn if 100 ms have passed since its last one.
    void keep_responsive() const
    {
        if (!m_busy) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - m_busy_last < std::chrono::milliseconds(100)) return;
        m_busy_last = now;
        m_busy();
    }

    // Wants and fears (sim_wants.cpp): the game's want trees roll each Sim's
    // wants and fears by its age, aspiration and personality; what happens
    // (the scripts' Want Satisfy, purchases, money, skills, needs, sleep)
    // fulfils them for aspiration points and opens up what follows. Kept for
    // every Sim while genie runs, by GUID.
    WantLibrary m_want_library;
    bool m_wants_tried = false;
    std::unordered_map<uint32_t, SimWants> m_sim_wants;
    mutable std::unordered_map<uint32_t, std::string> m_want_object_models; // an object's model, by GUID, for the panel
    // What each Sim was last seen as, to notice what changed.
    struct WantWatch {
        int32_t lot = -1;             // the lot it was last seen on
        std::array<int, 10> skill_points{}; // person data 9..18, in whole points
        std::array<float, 16> motives{};
        bool sleeping = false;
        int rolled_day = -1;          // the day of the last morning roll
        double six_hours = 0;         // when "six hours" last went by
    };
    std::unordered_map<uint32_t, WantWatch> m_want_watch;
    std::optional<int64_t> m_want_funds; // the funds as last seen
    double m_want_hours = 0;           // game hours since genie started (never goes back)
    void update_wants(double game_hours);
    // The game's checks of what a Sim may want or fear (group kWantChecks),
    // for its profile.
    void check_wants(WantProfile& who, const VmObject& sim);
    std::unordered_map<std::string, uint16_t> m_want_checks; // the scripts, by name
    WantProfile want_profile(const VmObject& sim, char age, float mood) const;
    // Something happened to the Sim `sim` (a GUID); fulfilled wants pay out.
    void want_event(uint32_t sim, const WantEvent& event);
    // An object bought from the catalog, for "Buy a ..." wants.
    void want_bought(uint32_t guid, int price);
    void fill_hud_wants(HudInfo& h, const VmObject& sim) const;
};

} // namespace genie
