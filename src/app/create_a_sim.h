#pragma once

#include "content/cas_catalog.h"
#include "content/model.h"
#include "content/resource_index.h"
#include "content/sim.h"
#include "content/sim_animation.h"
#include "content/string_table.h"
#include "gfx/lighting.h"
#include "gfx/math.h"
#include "gfx/model_renderer.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace genie {

// One Sim made in Create a Sim.
struct CasSim {
    std::string first_name;
    SimLook look;
    int hair_tone = cas::kBrown;
    bool fit = false; // the fitness button: the fit body shapes
    // Neat, outgoing, active, playful, nice: 0 to 10 each.
    std::array<int, 5> personality{5, 8, 6, 3, 3};
    // The face picked in step 2: a face archetype's name ("amarchcmed_cmed"),
    // empty for the default face.
    std::string face;
    // Step 3's face sliders, by face modifier name: -1 (the slider's left
    // end) to 1 (its right), 0 untouched.
    std::map<std::string, float> sculpt;
    // Step 3's region tabs: a face archetype for the brow, eyes, nose, mouth
    // and jaw (1 to 5), each over the face above; empty for none.
    std::array<std::string, 6> regions;
    int zodiac = 0;      // 0 Aries .. 11 Pisces
    int aspiration = 0;  // the game's aspiration flag (0 until picked)
    std::string biography;
    // The outfits picked for each category, by slot (body, top, bottom).
    std::map<uint32_t, std::vector<SimLook::Part>> outfits;
};

// Create a Sim: the game's own screen for making a household, drawn from
// its layouts in ui.package, with the Sim standing in the game's CAS studio.
// The six steps (name and genetics, heads, hair and face, makeup, clothing,
// personality) open the game's own panels; parts come from the game's
// catalog of skin entries.
// A family made in Create a Sim, for the neighborhood to take in.
struct CreatedFamily {
    std::string name;
    int64_t funds = 20000; // the game's kDefaultFamilyFunds
    struct Member {
        std::string first_name;
        char age = 'a', gender = 'f';
        int aspiration = 0, zodiac = 0;
        std::array<int, 5> personality{};
        std::vector<uint8_t> portrait; // 64x64 RGBA head shot, see-through around it
        // The Sim as Create a Sim built it (face shaped, dressed), with the
        // rig that poses it: the body it moves onto a lot with.
        std::shared_ptr<const Model> body;
        std::shared_ptr<const SimRig> rig;
    };
    std::vector<Member> members;
    struct Relation {
        enum class Kind { Sibling, Spouse, Parent } kind = Kind::Sibling;
        size_t a = 0, b = 0; // members; for Parent, a is the parent of b
    };
    std::vector<Relation> relations;
};

class CreateASim {
public:
    CreateASim(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);
    ~CreateASim();

    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    bool load(std::string& error);
    // The options' Reflections; off, the mirror is plain glass.
    void set_reflections(bool on) { m_reflections = on; }
    bool loaded() const { return m_loaded; }

    // Starts a new household with one new Sim.
    void begin();

    // Mouse in window pixels, keys and text from SDL. Each returns true when
    // the screen used the event.
    void mouse_move(float x, float y);
    void mouse_down(float x, float y, bool right);
    void mouse_up(float x, float y, bool right);
    void mouse_wheel(float amount);
    void key_down(int keycode, bool ctrl);
    void text_input(const char* utf8);
    // True while a name field takes typing (so keys don't reach shortcuts).
    // Typing a name, or a dialog open: Esc goes to Create a Sim rather than
    // closing it.
    bool typing() const { return m_editing != nullptr || m_tree_open; }

    void update(double dt);
    void draw(int width, int height);

    enum class Result { None, Cancelled, Accepted };
    // What the player chose since the last call: leave without a household,
    // or accept the household (then family_name() and household() hold it).
    Result take_result()
    {
        Result r = m_result;
        m_result = Result::None;
        return r;
    }
    const std::string& family_name() const { return m_family_name; }
    const std::vector<CasSim>& household() const { return m_household; }

    // The design size of the game's layouts, and where they are drawn in a
    // `width` x `height` window: the scale and the logical size. Exposed for tests.
    static void layout_scale(int width, int height, float& scale, float& logical_w, float& logical_h);

private:
    struct Panel {
        std::unique_ptr<ui::View> view;
        float x = 0, y = 0; // top left, in logical coordinates
    };
    bool make_view(uint32_t instance, std::unique_ptr<ui::View>& view, std::string& error);
    void place(Panel& panel, float logical_w, float logical_h);
    void lay_out(float logical_w, float logical_h);
    void show_step(int step);
    void refresh_panels();
    void rebuild_sim();
    void new_sim();
    CasSim& sim() { return m_household[static_cast<size_t>(m_current)]; }
    void set_age(char age);
    void set_gender(char gender);
    void set_skin_tone(int tone);
    void set_hair_tone(int tone);
    void put_on(uint32_t slot, const CasPart& part);
    void randomize();
    void set_zodiac(int sign);
    void click(Panel& panel, const ui::Element& e);
    void accept_sim();

    // The catalog grids: one in the hair panel and one in the clothing panel.
    struct Grid {
        Panel* panel = nullptr;
        ui::Element* area = nullptr;
        int columns = 3, rows = 3;
        int page = 0;
        std::vector<const CasPart*> items;
        std::vector<std::string> faces; // the head bin's: face archetypes ("" for the plain face)
        std::vector<int> overlays;      // step 4's: indexes into m_overlays (-1 for none)
        std::vector<int> modifiers;     // step 3's sliders: indexes into m_face_modifiers
        int hovered = -1;
        int count_per_page() const { return columns * rows; }
        int size() const { return static_cast<int>(items.size() + faces.size() + overlays.size() + modifiers.size()); }
        int pages() const { return size() == 0 ? 1 : (size() + count_per_page() - 1) / count_per_page(); }
    };
    void fill_hair_grid();
    void fill_head_grid();
    // The game's face archetypes: name, ages and genders.
    struct FaceArchetype {
        std::string name;
        uint32_t ages = 0, genders = 0;
    };
    std::vector<FaceArchetype> m_face_archetypes;
    void load_face_archetypes();
    void set_face(const std::string& face);
    // Step 4: what's worn over the face. Glasses and some facial hair are
    // meshes (the game's mesh overlays); eyebrows, makeup, stubble and the
    // rest of the facial hair are painted onto the face's texture (texture
    // overlays). Each is worn in a category, one at a time ("brows",
    // "lipstick", ...); each category also has an entry with no key: none.
    struct Overlay {
        std::string name;
        ResourceKey key;
        uint32_t ages = 0, genders = 0, subtype = 0;
        int hair_tone = 0; // 0 for any
        std::string category;
    };
    std::vector<Overlay> m_overlays;
    void load_overlays();
    int no_overlay(const std::string& category) const; // its none entry, -1 if none
    // Fits the Sim's painted and worn face overlays to it: eyebrows always,
    // in the hair's tone (and stubble and facial hair too), and none it's
    // too young or old for.
    void fit_overlays(CasSim& s) const;
    bool overlay_fits(const Overlay& o, const CasSim& s) const;
    int m_cosmetics_tab = 1; // the step 4 tab: its button's id less 0x6c6e0000 (0 eyebrows, 1 glasses, 2 makeup, 3 costume, 4 stubble, 5 facial hair)
    Grid m_overlay_grid;
    // The makeup tab's rows: eyeshadow, eyeliner, blush and lipstick.
    std::array<Grid, 4> m_makeup_grids;
    std::array<ui::Element*, 4> m_makeup_rows{};
    void fill_overlay_grid();
    void wear_overlay(int overlay);
    void fill_clothing_grid();
    void draw_grid(Grid& grid);
    int grid_cell_at(const Grid& grid, float x, float y) const;
    void pick(Grid& grid, int cell);

    // Thumbnails of parts, drawn in 3D and read back.
    struct Thumb {
        std::unique_ptr<gfx::Texture> texture;
        bool failed = false;
    };
    const gfx::Texture* thumbnail(const CasPart& part);
    void render_thumbnails(int width, int height);
    uint64_t m_ahead_after = 0; // when the next picture may be drawn ahead (SDL ticks)
    std::unordered_map<ResourceKey, Thumb, ResourceKeyHash> m_thumbs;
    std::deque<const CasPart*> m_thumb_queue;
    // Pictures of the current Sim's head with each face.
    std::unordered_map<std::string, Thumb> m_face_thumbs;
    std::deque<std::string> m_face_thumb_queue;
    std::string m_face_thumbs_for; // the Sim they show
    const gfx::Texture* face_thumbnail(const std::string& face);
    std::unique_ptr<gfx::ModelRenderer> m_thumb_renderer;
    // The pictures' models are put together on a thread of their own (from
    // its own copies of the parts' caches), so the studio keeps moving while
    // a bin fills; only the picture itself is drawn here, a few a frame.
    struct ThumbJob {
        SimLook look;
        ResourceKey part;     // a part's picture, or
        std::string face;     // a face or makeup picture (by m_face_thumbs' key)
        uint64_t generation = 0; // the Sim the face pictures were for
        std::shared_ptr<const Animation> idle; // stood in its first frame, as the Sim stands
        bool head = false;
        int tall = 0;
    };
    struct ThumbWorker;
    std::unique_ptr<ThumbWorker> m_thumb_worker;
    std::deque<std::pair<ThumbJob, std::shared_ptr<const Model>>> m_thumb_built; // waiting to be drawn
    uint64_t m_face_generation = 0;
    void submit_thumb(ThumbJob job);
    void finish_thumb(const ThumbJob& job, const Model* model);

    void load_studio();
    void load_cameras();
    void load_podium_dressing();
    float facing_yaw() const;
    void draw_scene(int width, int height);
    void draw_personality(const ui::Element& e, float x, float y, float w, float h);
    void draw_text_cursor();
    std::shared_ptr<const Animation> animation(const std::string& name);
    // A picture of a Sim or part, rendered into the back buffer's corner and read back.
    // A picture `width` by `height` (height = width when 0).
    std::vector<uint8_t> snapshot(const Model& model, bool head, int width, float yaw = 0.35f, int height = 0);
    // A grid cell's width over its height.
    float cell_aspect(const Grid& grid) const;
    // Draws a picture as large as it fits in a cell, its shape kept.
    void draw_fitted(const gfx::Texture& t, const gfx::FRect& cell);

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    std::optional<StringTable> m_aspiration_texts; // the aspirations' names and descriptions
    bool m_aspiration_texts_read = false;
    ui::View::SoundHandler m_sound;
    bool m_loaded = false;

    CasCatalog m_catalog;
    ModelLibrary m_models;
    SimBuilder m_builder{m_resources, m_models};

    Panel m_main;
    std::array<Panel, 6> m_steps; // the six steps' panels
    int m_step = 0;
    Panel* m_pressed_panel = nullptr;
    int m_pressed_member = -1;
    Grid m_hair_grid, m_clothes_grid, m_head_grid;
    uint32_t m_clothes_category = cas::kEveryday;
    uint32_t m_clothes_slot = cas::kBody;

    // The text field taking typing (first or family name), if any.
    ui::Element* m_editing = nullptr;
    Panel* m_editing_panel = nullptr;
    double m_blink = 0;

    // The 3D studio, and each household member's model.
    gfx::ModelRenderer m_scene;
    std::vector<gfx::ModelInstance> m_instances; // the studio

    // The standing mirror: the room drawn reflected in its plane into a
    // picture the glass then shows.
    struct Mirror {
        int instance = -1;     // the glass, in m_instances
        gfx::Vec3 corners[4];  // the glass in the space instances are drawn in
        unsigned framebuffer = 0, color = 0, depth = 0, program = 0, vao = 0, vbo = 0;
        int width = 0, height = 0;
        bool failed = false;
    } m_mirror;
    bool prepare_mirror(int width, int height);
    bool m_reflections = true; // the options' Reflections: the mirror shows the Sim
    void release_mirror();
    void draw_mirror_glass(const gfx::Mat4& vp, int width, int height);
    // `eye` is the camera, in the space instances are drawn in.
    void draw_reflection(const gfx::Mat4& vp, const gfx::Vec3& eye, const std::vector<gfx::ModelInstance>& instances, int width, int height);
    struct Visual {
        int model = -1;
        Model mesh; // posed copy
        SimRig rig;
        std::shared_ptr<const Animation> idle; // the breathing loop between the others
        // What it plays over the loop: the game's Create a Sim idles, picked
        // by personality, and its reactions to a new outfit or trait.
        std::vector<std::shared_ptr<const Animation>> queue;
        std::shared_ptr<const Animation> playing; // null while the loop plays
        float started = 0;    // when `playing` (or the loop) started
        float next_idle = 0;  // when it next does something, 0 to schedule
        bool interrupt = false; // the queue starts now
        std::vector<SimTransform> held;  // the pose being faded out of
        float fade_from = -1; // when that fade started
        std::vector<SimTransform> last;  // the last pose drawn
        uint32_t seed = 1;
        float phase = 0;
        bool portrait_due = true; // the household button's picture needs drawing
        std::vector<uint8_t> portrait;
        // The face meshes as built (by mesh), and where their vertices go in
        // the face layout, for shaping the face again.
        std::map<size_t, std::vector<float>> plain_positions, plain_normals;
        std::map<size_t, std::vector<int32_t>> face_layout;
        // The things its idles hold (a teddy bear, a book, juggling
        // balls), each its own posed copy, by the object's resource name.
        struct Prop {
            int model = -1;
            Model posed;
        };
        std::map<std::string, Prop> props;
    };
    std::vector<Visual> m_visuals; // by household member
    void build_visual(size_t member);
    void pose(size_t member, float yaw, const gfx::Vec3& at, float time, std::vector<gfx::ModelInstance>& out);
    // An object an idle shows: its model in the rest pose and its skeleton,
    // by resource name ("teddyBear"); null when the game has none.
    struct PropSource {
        std::shared_ptr<const Model> rest;
        SimSkeleton skeleton;
    };
    std::unordered_map<std::string, std::shared_ptr<const PropSource>> m_prop_sources;
    const PropSource* prop_source(const std::string& resource);
    // Shows what the playing idle holds at `tick`, as its events snap the
    // objects to the Sim's hand or body and their own animations move them.
    void show_props(Visual& v, float tick, const std::vector<SimTransform>& world, const gfx::Mat4& placed,
        std::vector<gfx::ModelInstance>& out);
    void drop_props(Visual& v);
    // A Create a Sim animation for the rig's age and gender: `stem` as in
    // "idle-neat" for "a-cas-idle-neat-f_anim". Null when the age has none.
    std::shared_ptr<const Animation> cas_animation(const SimRig& rig, std::string_view stem);
    // Queues a reaction on a member: to a trait set high or low (0 neat ..
    // 4 nice), or to new clothes (trait -1).
    void react(size_t member, int trait, bool high);
    void queue_stems(Visual& v, std::initializer_list<const char*> stems);
    std::unordered_map<std::string, std::shared_ptr<const Animation>> m_animations;
    // An idle layered over the Sim's breathing: what it doesn't key, the
    // breathing does (by the two animations' names).
    std::unordered_map<std::string, std::shared_ptr<const Animation>> m_layered;
    const Animation* layered(const Animation& over, const Animation* under);
    // A face archetype's shape: the face mesh's vertices, in its order.
    struct FaceShape {
        std::vector<float> positions, normals;
        std::vector<uint32_t> indices;
        std::vector<size_t> parts; // vertices in each part, in order
    };
    // A face mesh by its geometry's name, parts merged as stored.
    std::shared_ptr<FaceShape> load_face_geometry(const std::string& geometry, std::string& error);
    std::unordered_map<std::string, std::shared_ptr<const FaceShape>> m_face_shapes;
    std::shared_ptr<const FaceShape> face_shape(const std::string& archetype);
    // Gives the visual's face the archetype's shape; false when it doesn't fit.
    // Shapes the visual's face as the Sim has it: its archetype, region
    // archetypes and sliders (see the layout below).
    bool apply_face(Visual& v, const CasSim& s);
    // A shape in the layout, by archetype name; null if it can't be laid.
    const std::vector<float>* laid_shape(const std::string& archetype);
    std::unordered_map<std::string, std::vector<float>> m_laid_shapes;
    // A region's weight on each layout vertex, from the game's masks (1 brow .. 5 jaw).
    const std::vector<float>& region_weights(int region);
    std::array<std::vector<float>, 6> m_region_weights;
    std::array<bool, 6> m_region_tried{};
    // Step 3's tabs: 0 hair, 1 the whole face, 2 brow .. 6 jaw.
    int m_face_tab = 0;
    Grid m_arch_grid;  // the open face tab's archetypes
    Grid m_mod_grid;   // and its sliders
    void fill_face_tab();
    void draw_modifiers(Grid& grid);
    int m_sliding = -1; // the face modifier whose slider is held
    void slide(float x, float y, bool start);
    std::unordered_map<uint32_t, std::unique_ptr<gfx::Texture>> m_modifier_icons;
    const gfx::Texture* modifier_icon(uint32_t id);
    bool m_reshape_due = false;

    // Face sculpting. The game's face shapes are one mesh stored in a few
    // vertex orders; "the layout" is the order most share (the men's plain
    // faces among them), and each shape is put into it to be mixed.
    struct FaceModifier {
        std::string name;            // "face gaunt-plump"
        std::string geometry;        // its "..._tslocator_gmdc"
        uint32_t group = 0;          // 0 whole face, 1 brow, 2 eyes, 3 nose, 4 mouth, 5 jaw
        uint32_t ages = 0;           // the ages it's for (age_flag bits); a name has one per age
        uint32_t images[2] = {0, 0}; // the pictures at the slider's ends (ui.package)
        float limits[2] = {-1.5f, 1.5f}, scales[2] = {1, 1}; // negative, positive
        std::vector<float> delta;    // per layout vertex: the shape less the plain face
        bool tried = false;
    };
    std::vector<FaceModifier> m_face_modifiers;
    void load_face_modifiers();
    const std::vector<float>* modifier_delta(FaceModifier& m);
    FaceModifier* face_modifier(const std::string& name, char age);
    bool m_layout_tried = false;
    std::vector<uint32_t> m_layout;    // the layout's triangles
    std::vector<float> m_layout_plain; // the women's plain face, in the layout
    // Each vertex order met so far (by its triangles), and where its vertices go in the layout.
    std::vector<std::pair<std::vector<uint32_t>, std::vector<int32_t>>> m_layout_maps;
    bool prepare_layout();
    // Where each of a shape's vertices goes in the layout; null if unknown.
    const std::vector<int32_t>* to_layout(const FaceShape& shape);
    // Whether an archetype can be laid onto its plain face (see apply_face).
    bool face_usable(const std::string& archetype);
    std::unordered_map<std::string, bool> m_face_usable;
    gfx::Vec3 m_podium{0, 0, 0};      // game space
    gfx::Vec3 m_family_spot{0, 0, 0}; // where the household stands together
    float m_podium_turn[4] = {0, 0, 0, 1};
    float m_family_turn[4] = {0, 0, 0, 1};
    gfx::Vec3 m_stand{0, 0, 0}; // the podium's platform, where the Sim stands
    bool m_has_stand = false;
    // The game's cameras by age (toddler, child, teen, adult) and framing
    // (whole body, face), in game space.
    struct Camera {
        gfx::Vec3 eye, forward, up;
        bool found = false;
    };
    std::array<std::array<Camera, 2>, 4> m_cameras{};
    Camera m_family_camera;
    std::vector<std::pair<gfx::Vec3, float>> m_family_marks; // where each member stands (and faces) in the family view

    // The family view (the household together, family name, adding and
    // picking members) or editing one Sim through the six steps.
    bool m_editing_sim = false;
    std::optional<CasSim> m_before_edit; // the Sim as it was, for cancel; empty for a new Sim
    void edit_sim(int member);
    void finish_edit(bool keep);
    // The household members' buttons in the family view.
    struct Member {
        std::unique_ptr<ui::View> view;
        float x = 0, y = 0;
    };
    std::vector<Member> m_members; // one per Sim, then the "add" button
    int m_flyout = -1;             // the member whose Edit/Delete (or the add button's Create/Make a Child) is open
    void build_member_buttons();
    void place_member_buttons();
    void set_portrait(size_t member);
    void click_member(size_t index, const ui::Element& e);
    float m_sim_yaw = 0;          // the Sim's turn on the podium
    float m_spin = 0;             // radians per second while a rotate button is held
    float m_zoom = 0;             // 0 whole body .. 1 face
    float m_zoom_goal = 0;
    double m_time = 0;
    bool m_dragging = false;
    float m_drag_x = 0;
    gfx::Lighting m_light;
    float m_scale = 1, m_logical_w = 1024, m_logical_h = 768;
    int m_width = 0, m_height = 0;
    float m_mouse_x = -1, m_mouse_y = -1;

    // Family relationships, set in the family tree: between two members (by
    // index), one kind each. No entry means roommates.
public:
    struct Relation {
        enum class Kind { Sibling, Spouse, Parent } kind = Kind::Sibling;
        size_t a = 0, b = 0; // for Parent, a is the parent of b
    };
    const std::vector<Relation>& relations() const { return m_relations; }
    // The accepted family (after Result::Accepted).
    CreatedFamily created_family() const;

private:
    std::vector<Relation> m_relations, m_relations_before;
    Panel m_tree, m_relation;
    // The cards shown while the mouse is over a personality trait or an
    // aspiration in step 6.
    Panel m_trait_card, m_aspiration_card;
    void draw_hover_card();
    bool m_tree_open = false, m_relation_open = false;
    struct TreeNode {
        size_t member = 0;
        float x = 0, y = 0; // portrait's top left, logical
    };
    std::vector<TreeNode> m_tree_nodes;
    std::vector<std::unique_ptr<gfx::Texture>> m_tree_faces; // by member
    int m_drag = -1;          // the node being dragged
    float m_tree_drag_x = 0, m_tree_drag_y = 0;
    size_t m_rel_from = 0, m_rel_to = 0;
    std::vector<std::pair<int, ui::Element*>> m_rel_options; // choice (-1 roomie, else Kind) and its button
    int m_rel_choice = -1;
    Panel* m_tree_pressed = nullptr;
    void forget_member(size_t member);
    void open_tree();
    void close_tree(bool keep);
    void lay_out_tree();
    void draw_tree();
    void open_relation(size_t from, size_t to);
    void close_relation(bool keep);
    void set_relation(size_t a, size_t b, int choice);
    int relation_choice(size_t from, size_t to) const;
    bool tree_mouse_down(float x, float y);
    bool tree_mouse_move(float x, float y);
    bool tree_mouse_up(float x, float y);

    std::string m_family_name;
    std::vector<CasSim> m_household;
    int m_current = 0;
    uint32_t m_seed = 1;
    Result m_result = Result::None;
};

} // namespace genie
