#include "app/create_a_sim.h"

#include "content/hash.h"
#include "content/image.h"
#include "content/lot_architecture.h"
#include "content/lot_object.h"
#include "content/lot_openings.h"
#include "content/property_set.h"
#include "content/scenegraph.h"
#include "content/string_table.h"
#include "core/log.h"
#include "gfx/gl.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <limits>
#include <array>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <set>
#include <thread>
#include <unordered_map>

namespace genie {
namespace {

std::optional<int> layout_constant(const ui::Element* e, std::string_view key);

// The game's Create a Sim layouts in ui.package (1024x768 set).
constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kMainLayout = 0xCB980E50;
// The six steps' panels, in step order: name and genetics, heads (the head
// bin), hair and face, makeup, clothing, personality.
constexpr std::array<uint32_t, 6> kStepLayouts = {0xCB980E81, 0xCB980E88, 0xCB980E82, 0xCB980E85, 0xCB980E84, 0xCB980E83};
constexpr uint32_t kHairThumbLayout = 0xCB980E53;
constexpr uint32_t kHouseholdMemberLayout = 0xCB980E56;
constexpr uint32_t kFamilyTreeLayout = 0x2C054EF0;    // the family tree dialog
constexpr uint32_t kRelationLayout = 0x2C054EF3;      // "Make %s a ..." over it
constexpr uint32_t kTraitCardLayout = 0xCB980E90;      // a personality trait: name and description
constexpr uint32_t kAspirationCardLayout = 0xCB980E91; // an aspiration: name, description and its wants
constexpr float kDesignW = 1024, kDesignH = 768;

// Objects in the CAS lot that draw nothing (controllers, markers, the
// household's inventory kept at the origin).
bool studio_object(const LotObject& o)
{
    if (o.position[0] == 0 && o.position[1] == 0) return false;
    for (const char* none : {"nullModel", "placeholder", "noModel"}) {
        if (o.resource == none) return false;
    }
    return o.kind == "cObject" || o.kind == "cAnimatable";
}

// The game's zodiac signs' personalities (neat, outgoing, active, playful,
// nice), Aries first.
constexpr std::array<std::array<int, 5>, 12> kZodiac = {{
    {5, 8, 6, 3, 3}, {5, 5, 3, 8, 4}, {4, 7, 8, 3, 3}, {6, 3, 6, 4, 6}, {4, 10, 4, 4, 3}, {9, 2, 6, 3, 5},
    {2, 8, 2, 6, 7}, {6, 5, 8, 3, 3}, {2, 3, 9, 7, 4}, {7, 4, 1, 8, 5}, {4, 4, 4, 7, 6}, {5, 3, 7, 3, 7},
}};
constexpr const char* kZodiacNames[] = {"aries", "taurus", "gemini", "cancer", "leo", "virgo", "libra", "scorpio",
    "sagitarius", "capricorn", "aquarius", "pisces"};
constexpr const char* kTraitBars[] = {"sloppy neat", "outgoing", "active", "playful", "nice"};

// The game's aspirations by their buttons' captions, with its aspiration flags.
constexpr std::pair<const char*, int> kAspirations[] = {
    {"Romance Aspiration", 1}, {"Family Aspiration", 2}, {"Fortune Aspiration", 4}, {"Reputation Aspiration", 16},
    {"Knowledge Aspiration", 32}, {"Grow Up Aspiration", 64},
};

// Outfit categories by the clothing panel's buttons and titles.
struct ClothesCategory {
    const char* button;
    const char* title;
    uint32_t category;
};
constexpr ClothesCategory kClothes[] = {
    {"Everyday", "Choose Everyday Outfit", cas::kEveryday}, {"Formal", "Choose Formal Outfit", cas::kFormal},
    {"Undies", "Choose Undies", cas::kUnderwear}, {"PJs", "Choose PJs", cas::kPajamas},
    {"Swimwear", "Choose Swimwear", cas::kSwimwear}, {"Athletic", "Choose Athletic Outfit", cas::kAthletic},
};

void show(ui::Element* e, bool shown)
{
    if (e) e->set("winflag_visible", shown ? "yes" : "no");
}

bool shown(const ui::Element* e) { return e && e->get_bool("winflag_visible", true); }

// Shown along with everything it sits in.
bool visible_in(ui::View& view, const ui::Element* e)
{
    (void)view;
    for (; e; e = e->parent) {
        if (!shown(e)) return false;
    }
    return true;
}

ui::Element* find_tip(ui::Element* e, std::string_view tip)
{
    if (!e) return nullptr;
    if (e->get("tiptext").value_or("") == tip) return e;
    for (auto& c : e->children) {
        if (ui::Element* f = find_tip(c.get(), tip)) return f;
    }
    return nullptr;
}

// An element's top left in its layout's coordinates.
void absolute(const ui::Element& e, float& x, float& y)
{
    x = 0;
    y = 0;
    for (const ui::Element* p = &e; p; p = p->parent) {
        x += p->area.x;
        y += p->area.y;
    }
}

// The "xxxxxxxx:bl" marker a panel names its anchor with: the anchor's id,
// and where the marker sits in the panel.
ui::Element* anchor_marker(ui::Element& e, uint32_t& anchor)
{
    const std::string_view c = e.get("caption").value_or("");
    if (c.size() == 11 && c[8] == ':') {
        anchor = static_cast<uint32_t>(std::strtoul(std::string(c.substr(0, 8)).c_str(), nullptr, 16));
        return &e;
    }
    for (auto& child : e.children) {
        if (ui::Element* m = anchor_marker(*child, anchor)) return m;
    }
    return nullptr;
}

std::string caption_of(const ui::Element& e) { return std::string(e.get("caption").value_or("")); }

// The parts that stay when the clothes change: the head's, and what's worn
// or painted on the face.
bool worn_over_face(const std::string& category)
{
    for (const char* c : {"hair", "face", "glasses", "facialhair", "stubble", "brows", "lipstick", "costume", "blush", "eyeliner", "eyeshadow"}) {
        if (category == c) return true;
    }
    return false;
}

// A tone GUID caption ("00000002-0000-...") as its number, or 0.
int tone_caption(const ui::Element& e)
{
    const std::string c = caption_of(e);
    if (c.size() != 36 || c[8] != '-') return 0;
    return static_cast<int>(std::strtoul(c.substr(0, 8).c_str(), nullptr, 16));
}

int personality_total(char age)
{
    // Toddlers and children have fewer points to spend in the game, but
    // Create a Sim gives every age the same 25.
    (void)age;
    return 25;
}

// A transform node's translation and rotation in a raw CRES, by node name.
// Create a Sim's camera markers sit in the podium's model, whose other nodes
// (viewer and light nodes) the scenegraph reader doesn't take, so they are
// found by name: name, child count, 6 bytes per child, translation, rotation.
bool find_node(const std::vector<uint8_t>& cres, std::string_view name, float t[3], float q[4])
{
    // The node's name is a length-prefixed string (so "glass_rot" isn't
    // found inside "CASPodiumArea_glass_rot_mirror_camera").
    auto at = cres.begin();
    for (;;) {
        at = std::search(at, cres.end(), name.begin(), name.end());
        if (at == cres.end()) return false;
        if (at != cres.begin() && *(at - 1) == static_cast<uint8_t>(name.size())) break;
        ++at;
    }
    size_t i = static_cast<size_t>(at - cres.begin()) + name.size();
    uint32_t children = 0;
    if (i + 4 > cres.size()) return false;
    std::memcpy(&children, &cres[i], 4);
    if (children > 64) return false;
    i += 4 + 6 * static_cast<size_t>(children);
    if (i + 28 > cres.size()) return false;
    std::memcpy(t, &cres[i], 12);
    std::memcpy(q, &cres[i + 12], 16);
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return std::abs(n - 1) < 0.01f;
}

// Turns `v` by the unit quaternion `q` (x, y, z, w).
gfx::Vec3 turn(const float q[4], gfx::Vec3 v)
{
    const gfx::Vec3 u{q[0], q[1], q[2]};
    const float w = q[3];
    const gfx::Vec3 a = gfx::cross(u, v);
    const gfx::Vec3 b = gfx::cross(u, a);
    return v + a * (2 * w) + b * 2;
}

// Game space (Z up) to the renderer's mirrored scene space, as the lot view draws it.
gfx::Vec3 to_scene(gfx::Vec3 p) { return {p.x, p.z, -p.y}; }

} // namespace

// The thread the bins' pictures are built on.
struct CreateASim::ThumbWorker {
    explicit ThumbWorker(const ResourceIndex& resources) : models(resources), builder(resources, models), thread([this] { run(); }) {}
    ~ThumbWorker()
    {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        wake.notify_all();
        thread.join();
    }
    void add(ThumbJob job)
    {
        {
            std::lock_guard lock(mutex);
            jobs.push_back(std::move(job));
        }
        wake.notify_one();
    }
    // Models built since last asked, and whether any are still to build.
    bool take(std::deque<std::pair<ThumbJob, std::shared_ptr<const Model>>>& out)
    {
        std::lock_guard lock(mutex);
        for (auto& d : done) out.push_back(std::move(d));
        done.clear();
        return !jobs.empty() || busy;
    }
    void drop_faces(uint64_t before)
    {
        std::lock_guard lock(mutex);
        std::erase_if(jobs, [&](const ThumbJob& j) { return !j.face.empty() && j.generation < before; });
    }
    void run()
    {
        for (;;) {
            ThumbJob job;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return stop || !jobs.empty(); });
                if (stop) return;
                job = std::move(jobs.front());
                jobs.pop_front();
                busy = true;
            }
            std::string error;
            SimRig rig;
            std::shared_ptr<const Model> model = builder.build(job.look, error, nullptr, job.idle ? &rig : nullptr);
            if (model && job.idle && job.idle->duration_ticks > 0 && !rig.skeleton.bones.empty()) model = posed(*model, rig, *job.idle);
            std::lock_guard lock(mutex);
            done.push_back({std::move(job), std::move(model)});
            busy = false;
        }
    }

    // The model in the idle's first frame, as the Sim in the studio stands
    // (a model as built has its arms lowered by rule, which teens' arms
    // don't take well).
    static std::shared_ptr<const Model> posed(const Model& built, const SimRig& rig, const Animation& idle)
    {
        auto out = std::make_shared<Model>(built);
        const auto by_bone = joint_transforms(rig.skeleton, pose_skeleton(rig.skeleton, idle, 0));
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (size_t m = 0; m < out->meshes.size(); ++m) {
            ModelMesh& mesh = out->meshes[m];
            if (m < rig.meshes.size() && !rig.meshes[m].positions.empty()) skin_sim_mesh(rig.meshes[m], by_bone, mesh);
            for (size_t v = 0; v + 2 < mesh.vertices.size(); v += 8) {
                for (size_t c = 0; c < 3; ++c) lo[c] = std::min(lo[c], mesh.vertices[v + c]), hi[c] = std::max(hi[c], mesh.vertices[v + c]);
            }
        }
        if (lo[0] <= hi[0]) {
            std::memcpy(out->bounds_min, lo, sizeof lo);
            std::memcpy(out->bounds_max, hi, sizeof hi);
        }
        return out;
    }

    ModelLibrary models;
    SimBuilder builder;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<ThumbJob> jobs;
    std::deque<std::pair<ThumbJob, std::shared_ptr<const Model>>> done;
    bool busy = false;
    bool stop = false;
    std::thread thread; // last, so it starts with the rest ready
};

CreateASim::CreateASim(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
    uint8_t language)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_font(font)
    , m_styles(styles)
    , m_language(language)
    , m_models(resources)
{
}

CreateASim::~CreateASim()
{
    m_thumb_worker.reset(); // its thread stops before the rest goes
    release_mirror();
}

void CreateASim::layout_scale(int width, int height, float& scale, float& logical_w, float& logical_h)
{
    // The layouts keep their shape: the full 768 rows fill the window's
    // height, and a wide window gets more room beside them.
    const float w = static_cast<float>(std::max(width, 1)), h = static_cast<float>(std::max(height, 1));
    scale = std::min(w / kDesignW, h / kDesignH);
    logical_w = w / scale;
    logical_h = h / scale;
}

bool CreateASim::make_view(uint32_t instance, std::unique_ptr<ui::View>& view, std::string& error)
{
    view = std::make_unique<ui::View>(m_renderer, m_resources);
    view->set_font(m_font, m_styles);
    view->set_language(m_language);
    view->set_sound_handler(m_sound);
    return view->load(ResourceKey{type_ids::UIScript, kUiGroup, instance, 0}, error);
}

bool CreateASim::load(std::string& error)
{
    if (!make_view(kMainLayout, m_main.view, error)) return false;
    if (!make_view(kFamilyTreeLayout, m_tree.view, error)) return false;
    if (!make_view(kRelationLayout, m_relation.view, error)) return false;
    // The hover cards are extras: Create a Sim works without them.
    {
        std::string card_error;
        if (!make_view(kTraitCardLayout, m_trait_card.view, card_error)) m_trait_card.view.reset();
        if (!make_view(kAspirationCardLayout, m_aspiration_card.view, card_error)) m_aspiration_card.view.reset();
        if (!m_trait_card.view || !m_aspiration_card.view) log::debug("Create a Sim: a hover card is missing: {}", card_error);
    }
    for (size_t i = 0; i < kStepLayouts.size(); ++i) {
        if (!make_view(kStepLayouts[i], m_steps[i].view, error)) return false;
    }
    if (!m_scene.init(error)) return false;
    auto loader = [this](const std::string& name, const DbpfPackage* local, std::vector<uint8_t>& rgba, int& w, int& h) {
        std::string e;
        return m_models.load_texture(name, rgba, w, h, e, local);
    };
    m_scene.set_texture_loader(loader);
    m_thumb_renderer = std::make_unique<gfx::ModelRenderer>();
    if (!m_thumb_renderer->init(error)) return false;
    m_thumb_renderer->set_texture_loader(loader);

    // The main layout: the household bar, the puck and the steps.
    ui::Element* root = m_main.view->root();
    show(m_main.view->find_caption("CreateSim Controls"), true);
    show(m_main.view->find_caption("sim chooser"), false);
    m_main.view->set_custom_draw([this](const ui::Element& e, float, float, float, float) {
        if (&e == m_editing) draw_text_cursor();
    });
    (void)root;

    // Steps: each panel's grids, bars and fields.
    for (Panel& p : m_steps) {
        p.view->set_custom_draw([this, &p](const ui::Element& e, float x, float y, float w, float h) {
            if (m_hair_grid.panel == &p && &e == m_hair_grid.area) draw_grid(m_hair_grid);
            if (m_clothes_grid.panel == &p && &e == m_clothes_grid.area) draw_grid(m_clothes_grid);
            if (m_head_grid.panel == &p && &e == m_head_grid.area) draw_grid(m_head_grid);
            if (m_overlay_grid.panel == &p && &e == m_overlay_grid.area) draw_grid(m_overlay_grid);
            for (Grid& g : m_makeup_grids) {
                if (g.panel == &p && &e == g.area) draw_grid(g);
            }
            if (m_arch_grid.panel == &p && &e == m_arch_grid.area) draw_grid(m_arch_grid);
            if (m_mod_grid.panel == &p && &e == m_mod_grid.area) draw_modifiers(m_mod_grid);
            if (&p == &m_steps[5]) draw_personality(e, x, y, w, h);
            if (&e == m_editing) draw_text_cursor();
        });
    }
    // The personality bars' lit layers are drawn by draw_personality.
    for (const char* bar : {"sloppy neat", "outgoing", "active", "playful", "nice", "total"}) {
        if (ui::Element* e = m_steps[5].view->find_caption(bar); e && e->children.size() > 1) show(e->children[1].get(), false);
    }
    // Captions keep the layout editor's XML escapes; show them as text.
    auto unescape = [](ui::View& view) {
        std::function<void(ui::Element&)> walk = [&](ui::Element& e) {
            std::string c = caption_of(e);
            if ((c.find('&') != std::string::npos && c.find(';') != std::string::npos) || c.find('\r') != std::string::npos) {
                std::erase(c, '\r');
                for (auto [from, to] : {std::pair{"&amp;", "&"}, {"&apos;", "'"}, {"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}}) {
                    for (size_t at; (at = c.find(from)) != std::string::npos;) c.replace(at, std::strlen(from), to);
                }
                view.set_text(&e, c);
            }
            for (auto& child : e.children) walk(*child);
        };
        if (view.root()) walk(*view.root());
    };
    unescape(*m_main.view);
    unescape(*m_tree.view);
    unescape(*m_relation.view);
    for (Panel& p : m_steps) unescape(*p.view);
    // The Sim's name under the step buttons sits in the middle of its box,
    // as the name fields do (its layout says top, for a box one line high).
    std::function<void(ui::Element&)> centre_name = [&](ui::Element& e) {
        if (e.clsid == "GZWinText" && caption_of(e) == "Enter First Name") e.set("align", "leftcenter");
        for (auto& child : e.children) centre_name(*child);
    };
    if (m_main.view->root()) centre_name(*m_main.view->root());
    // Step 1 keeps its biography closed.
    show(m_steps[0].view->find_caption("Biography"), false);
    // Step 3 opens on hair.
    show(m_steps[2].view->find_caption("Hair"), true);
    m_hair_grid.panel = &m_steps[2];
    m_hair_grid.area = m_steps[2].view->find_caption("hair component");
    if (m_hair_grid.area) {
        for (auto& c : m_hair_grid.area->children) {
            if (c->clsid == "GZWinGrid") m_hair_grid.area = c.get();
        }
    }
    // Step 3's face tabs: their grids move with the tab (fill_face_tab).
    m_arch_grid.panel = m_mod_grid.panel = &m_steps[2];
    m_mod_grid.columns = 2;
    // Step 2: the head bin.
    m_head_grid.panel = &m_steps[1];
    m_head_grid.area = m_steps[1].view->find(0x4011);
    // Step 4: the big overlays grid (glasses, facial hair), three by three.
    m_overlay_grid.panel = &m_steps[3];
    if (ui::Element* component = m_steps[3].view->find(0x6ca52066)) {
        for (auto& c : component->children) {
            if (c->id == 0x4011) m_overlay_grid.area = c.get();
        }
    }
    // Its makeup tab's rows, each a strip of its own.
    constexpr std::array<uint32_t, 4> kMakeupRows{0x6ca52069, 0xad474c78, 0x6ca52068, 0x6ca52067}; // eyeshadow, eyeliner, blush, lipstick
    for (size_t r = 0; r < kMakeupRows.size(); ++r) {
        Grid& g = m_makeup_grids[r];
        g.panel = &m_steps[3];
        m_makeup_rows[r] = m_steps[3].view->find(kMakeupRows[r]);
        if (!m_makeup_rows[r]) continue;
        for (auto& c : m_makeup_rows[r]->children) {
            if (c->id == 0x4011) g.area = c.get();
        }
        g.columns = layout_constant(m_makeup_rows[r], "kOverlayGridNumColumns").value_or(3);
        g.rows = layout_constant(m_makeup_rows[r], "kOverlayGridNumRows").value_or(1);
    }
    // Step 5: the clothing grid, everyday outfits first.
    m_clothes_grid.panel = &m_steps[4];
    for (auto& c : m_steps[4].view->root()->children) {
        for (auto& g : c->children) {
            if (g->clsid == "GZWinGrid") m_clothes_grid.area = g.get();
        }
    }

    load_studio();

    m_catalog.load(m_resources);
    load_face_archetypes();
    load_overlays();
    log::info("Create a Sim: {} catalog parts, {} studio models, main layout {} elements", m_catalog.size(), m_instances.size(),
        m_main.view->stats().elements);
    m_loaded = true;
    return true;
}

void CreateASim::begin()
{
    for (Visual& v : m_visuals) {
        if (v.model >= 0) m_scene.remove(v.model);
        drop_props(v);
    }
    m_visuals.clear();
    m_household.clear();
    m_relations.clear();
    m_tree_open = m_relation_open = false;
    m_family_name.clear();
    m_result = Result::None;
    m_editing = nullptr;
    m_flyout = -1;
    m_seed = static_cast<uint32_t>(SDL_GetTicks()) * 2654435761u | 1u;
    // The game opens on the family view of an empty household, in the
    // podium room, waiting for the family name.
    m_before_edit.reset();
    m_editing_sim = false;
    m_current = 0;
    build_member_buttons();
    m_editing = m_main.view->find_caption("Enter Family Name");
    m_editing_panel = &m_main;
    refresh_panels();
}

void CreateASim::new_sim()
{
    CasSim s;
    s.look.age = 'a';
    s.look.gender = (m_household.size() % 2 == 0) ? 'f' : 'm';
    s.look.skin_tone = 2;
    s.hair_tone = cas::kBrown;
    m_household.push_back(std::move(s));
    m_current = static_cast<int>(m_household.size()) - 1;
    randomize();
    edit_sim(m_current);
}

// ---------------------------------------------------------------- the studio

void CreateASim::load_studio()
{
    // The game's CAS lot: a room with a podium and a big window, its walls,
    // floors and objects drawn as the lot has them.
    const DbpfPackage* lot = nullptr;
    for (const auto& pkg : m_resources.packages()) {
        if (pkg->path().filename() == "CAS!.package") lot = pkg.get();
    }
    if (!lot) {
        log::warn("Create a Sim: no CAS lot (GlobalLots/CAS!.package); the Sim stands on its own");
        return;
    }
    std::vector<LotObject> objects;
    for (const auto& e : lot->entries()) {
        if (e.key.type != type_ids::LotObject) continue;
        std::string err;
        auto data = lot->read(e, err);
        auto obj = data ? LotObject::parse(*data, err) : std::nullopt;
        if (!obj) continue;
        if (obj->resource == "CASPodiumArea") {
            m_podium = {obj->position[0], obj->position[1], obj->position[2]};
            std::memcpy(m_podium_turn, obj->rotation, sizeof m_podium_turn);
        }
        if (obj->resource == "CASFamilyArea") {
            m_family_spot = {obj->position[0], obj->position[1], obj->position[2]};
            std::memcpy(m_family_turn, obj->rotation, sizeof m_family_turn);
        }
        if (studio_object(*obj)) objects.push_back(std::move(*obj));
    }
    std::vector<WallOpening> openings;
    for (size_t i = 0; i < objects.size(); ++i) {
        const LotObject& o = objects[i];
        std::string err;
        auto model = m_models.load(o.resource + "_cres", err);
        if (!model) {
            log::debug("Create a Sim: studio object {} not drawn: {}", o.resource, err);
            continue;
        }
        if (is_opening_name(o.resource)) {
            std::string lower = o.resource;
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (auto shape = measure_opening(*model, lower.starts_with("door"))) add_openings(o, i, *shape, openings);
        }
        const gfx::Mat4 world = gfx::Mat4::translation(o.position[0], o.position[1], o.position[2]) *
            gfx::Mat4::rotation(o.rotation[0], o.rotation[1], o.rotation[2], o.rotation[3]);
        m_instances.push_back({m_scene.add(*model), gfx::Mat4::game_to_view() * world});
    }

    load_cameras();
    load_podium_dressing();

    std::string error;
    auto arch = LotArchitecture::load(*lot, error);
    if (!arch) {
        log::warn("Create a Sim: the studio's walls and floors are unavailable: {}", error);
        return;
    }
    size_t failures = 0;
    const auto materials = load_catalog_materials(m_resources, failures);
    const auto catalog = [&](uint32_t guid) -> const std::string* {
        auto it = materials.find(guid);
        return it == materials.end() ? nullptr : &it->second;
    };
    auto resolve = [&](const std::string& name, const char* fallback) {
        if (auto m = m_models.shared_material(name)) return *m;
        if (auto m = m_models.shared_material(fallback)) return *m;
        ModelMaterial plain;
        plain.texture = std::string(fallback) + "_txtr";
        for (float& d : plain.diffuse) d = 0.8f;
        return plain;
    };
    Model room;
    room.name = "cas_studio";
    auto add = [&](const std::vector<LotMesh>& meshes, const char* fallback, int depth_bias) {
        for (const LotMesh& g : meshes) {
            ModelMesh mesh;
            mesh.material = resolve(g.material, g.material == kFloorEdgeMaterial ? kFloorEdgeMaterial : fallback);
            mesh.material.depth_bias = depth_bias;
            mesh.vertices = g.vertices;
            mesh.indices = g.indices;
            room.meshes.push_back(std::move(mesh));
        }
    };
    add(build_floors(*arch, [&](const std::string& v) { return floor_material_name(v, catalog); }), kFloorFallbackMaterial, 2);
    add(build_walls(*arch, [&](const std::string& v) { return wall_material_name(v, catalog); }, openings), kWallFallbackMaterial, 0);
    if (!room.meshes.empty()) m_instances.push_back({m_scene.add(room), gfx::Mat4::game_to_view()});
    log::info("Create a Sim: studio of {} objects, {} wall and floor meshes; podium at ({:.1f}, {:.1f}, {:.1f})", objects.size(),
        room.meshes.size(), m_podium.x, m_podium.y, m_podium.z);
}

void CreateASim::load_podium_dressing()
{
    // The podium's own model holds the room's dressing: the picture frames,
    // the standing mirror, the chair and the wall lights (on "root_rot"), the
    // floor medallion the Sim stands on ("platform_rot") and the mirror's
    // glass. Its node tree has a node genie's reader stops at, so its shapes
    // are placed here from the nodes' transforms.
    std::string error;
    auto cres = m_resources.read(key_from_name("CASPodiumArea_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error);
    if (!cres) return;
    auto node = [&](const char* name) {
        float t[3], q[4];
        if (!find_node(*cres, name, t, q)) return std::optional<gfx::Mat4>{};
        return std::optional{gfx::Mat4::translation(t[0], t[1], t[2]) * gfx::Mat4::rotation(q[0], q[1], q[2], q[3])};
    };
    const gfx::Mat4 podium = gfx::Mat4::translation(m_podium.x, m_podium.y, m_podium.z) *
        gfx::Mat4::rotation(m_podium_turn[0], m_podium_turn[1], m_podium_turn[2], m_podium_turn[3]);
    const auto root_trans = node("root_trans"), root_rot = node("root_rot");
    const auto platform_trans = node("platform_trans"), platform_rot = node("platform_rot");
    const auto glass_trans = node("glass_trans"), glass_rot = node("glass_rot");
    size_t drawn = 0;
    auto add = [&](const char* shape, const gfx::Mat4& world) {
        std::string e;
        auto loaded = m_models.load_shape(shape, e);
        if (!loaded) {
            log::debug("Create a Sim: {} not drawn: {}", shape, e);
            return std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>>{};
        }
        // The medallion and its soft ground shadow lie just over the floor:
        // the floor under the shadow under the medallion (the floor's own
        // bias is 2).
        Model model = *loaded;
        for (ModelMesh& mesh : model.meshes) {
            if (mesh.part.find("floormedallion") == std::string::npos) continue;
            mesh.material.depth_bias = mesh.part.find("groundshadow") != std::string::npos ? 3 : 4;
        }
        m_instances.push_back({m_scene.add(model), gfx::Mat4::game_to_view() * world});
        ++drawn;
        return std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>>{
            {{model.bounds_min[0], model.bounds_min[1], model.bounds_min[2]}, {model.bounds_max[0], model.bounds_max[1], model.bounds_max[2]}}};
    };
    if (root_trans && root_rot) {
        const gfx::Mat4 root = podium * *root_trans * *root_rot;
        add("CASPodiumArea_root_rot_shpe", root);
        if (platform_trans && platform_rot) add("CASPodiumArea_platform_rot_shpe", root * *platform_trans * *platform_rot);
    }
    if (glass_trans && glass_rot) {
        const gfx::Mat4 world = gfx::Mat4::game_to_view() * podium * *glass_trans * *glass_rot;
        if (const auto bounds = add("CASPodiumArea_glass_rot_shpe", podium * *glass_trans * *glass_rot)) {
            // The glass is flat: its corners are its bounds across the two
            // wide axes, half way through the thin one.
            const auto& [lo, hi] = *bounds;
            int thin = 0;
            for (int k = 1; k < 3; ++k) {
                if (hi[static_cast<size_t>(k)] - lo[static_cast<size_t>(k)] < hi[static_cast<size_t>(thin)] - lo[static_cast<size_t>(thin)]) thin = k;
            }
            const int a = (thin + 1) % 3, b = (thin + 2) % 3;
            const float ab[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            for (int c = 0; c < 4; ++c) {
                float p[3];
                p[thin] = (lo[static_cast<size_t>(thin)] + hi[static_cast<size_t>(thin)]) / 2;
                p[a] = ab[c][0] ? hi[static_cast<size_t>(a)] : lo[static_cast<size_t>(a)];
                p[b] = ab[c][1] ? hi[static_cast<size_t>(b)] : lo[static_cast<size_t>(b)];
                const float* m = world.m;
                m_mirror.corners[c] = {m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12], m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
                    m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]};
            }
            m_mirror.instance = static_cast<int>(m_instances.size()) - 1;
        }
    }
    log::info("Create a Sim: {} of the podium's 3 shapes drawn", drawn);
}

void CreateASim::load_cameras()
{
    // The podium's model marks where the Sim stands (its platform) and where
    // the camera goes for each age: one framing the clothes (whole body) and
    // one the face. They're in the podium's space.
    std::string error;
    auto cres = m_resources.read(key_from_name("CASPodiumArea_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error);
    if (!cres) {
        log::warn("Create a Sim: no podium model for the camera: {}", error);
        return;
    }
    auto place = [&](gfx::Vec3 local) {
        const gfx::Vec3 p = turn(m_podium_turn, local);
        return gfx::Vec3{p.x + m_podium.x, p.y + m_podium.y, p.z + m_podium.z};
    };
    float rt[3], rq[4], pt[3], pq[4];
    if (find_node(*cres, "root_trans", rt, rq) && find_node(*cres, "platform_trans", pt, pq)) {
        const gfx::Vec3 on_root = turn(rq, {pt[0], pt[1], pt[2]});
        m_stand = place({on_root.x + rt[0], on_root.y + rt[1], on_root.z + rt[2]});
        m_has_stand = true;
    }
    const char* ages[] = {"toddler", "child", "teen", "adult"};
    for (int a = 0; a < 4; ++a) {
        for (int kind = 0; kind < 2; ++kind) {
            float t[3], q[4];
            if (!find_node(*cres, std::format("camera_{}_{}", kind == 0 ? "clothes" : "face", ages[a]), t, q)) continue;
            Camera& c = m_cameras[static_cast<size_t>(a)][static_cast<size_t>(kind)];
            c.eye = place({t[0], t[1], t[2]});
            // The camera looks along its +Y with +Z up.
            c.forward = turn(m_podium_turn, turn(q, {0, 1, 0}));
            c.up = turn(m_podium_turn, turn(q, {0, 0, 1}));
            c.found = true;
        }
    }
    // The family view: where each member stands, and the camera on them.
    m_family_marks.clear();
    if (auto family = m_resources.read(key_from_name("CASFamilyArea_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error)) {
        auto on_family = [&](gfx::Vec3 local) {
            const gfx::Vec3 p = turn(m_family_turn, local);
            return gfx::Vec3{p.x + m_family_spot.x, p.y + m_family_spot.y, p.z + m_family_spot.z};
        };
        float t[3], q[4];
        if (find_node(*family, "camera_family_0", t, q)) {
            m_family_camera.eye = on_family({t[0], t[1], t[2]});
            m_family_camera.forward = turn(m_family_turn, turn(q, {0, 1, 0}));
            m_family_camera.up = turn(m_family_turn, turn(q, {0, 0, 1}));
            m_family_camera.found = true;
        }
        for (int i = 0; i < 8; ++i) {
            if (!find_node(*family, std::format("slot_casstudio_simmark_{}", i), t, q)) break;
            const gfx::Vec3 d = turn(m_family_turn, turn(q, {0, 1, 0}));
            m_family_marks.push_back({on_family({t[0], t[1], t[2]}), std::atan2(-d.x, d.y)});
        }
        // The first members take the front row, nearest the middle of the
        // shot, so nobody stands behind someone else until the row is full.
        if (m_family_camera.found && !m_family_marks.empty()) {
            const gfx::Vec3 eye = m_family_camera.eye, fwd = m_family_camera.forward;
            auto off_center = [&](const gfx::Vec3& p) {
                const gfx::Vec3 v{p.x - eye.x, p.y - eye.y, 0};
                return std::abs(v.x * fwd.y - v.y * fwd.x);
            };
            auto depth = [&](const gfx::Vec3& p) { return (p.x - eye.x) * fwd.x + (p.y - eye.y) * fwd.y; };
            float nearest = depth(m_family_marks.front().first);
            for (const auto& m : m_family_marks) nearest = std::min(nearest, depth(m.first));
            auto row = [&](const gfx::Vec3& p) { return depth(p) - nearest > 0.3f ? 1 : 0; };
            std::stable_sort(m_family_marks.begin(), m_family_marks.end(), [&](const auto& l, const auto& r) {
                if (row(l.first) != row(r.first)) return row(l.first) < row(r.first);
                return off_center(l.first) < off_center(r.first);
            });
        }
    }
    log::info("Create a Sim: the Sim stands at ({:.2f}, {:.2f}); clothes camera {}; family camera {} with {} places", m_stand.x,
        m_stand.y, m_cameras[3][0].found ? "found" : "missing", m_family_camera.found ? "found" : "missing", m_family_marks.size());
}

// ---------------------------------------------------------------- the Sim

void CreateASim::randomize()
{
    m_seed = m_seed * 1664525u + 1013904223u;
    CasSim& s = sim();
    s.look = m_catalog.default_look(s.look.age, s.look.gender, s.look.skin_tone, s.hair_tone, m_seed >> 8);
    s.outfits.clear();
    s.outfits[cas::kEveryday] = {};
    for (const auto& p : s.look.parts) {
        if (p.category != "hair" && p.category != "face") s.outfits[cas::kEveryday].push_back(p);
    }
    set_zodiac(static_cast<int>((m_seed >> 4) % 12));
    rebuild_sim();
}

void CreateASim::set_age(char age)
{
    CasSim& s = sim();
    if (s.look.age == age) return;
    s.look.age = age;
    if (age == 'e') s.hair_tone = cas::kGrey;
    else if (s.hair_tone == cas::kGrey) s.hair_tone = cas::kBrown;
    // A new age has its own parts: start again from its defaults, keeping
    // the hair style's look where that age has it.
    s.look = m_catalog.default_look(age, s.look.gender, s.look.skin_tone, s.hair_tone, m_seed >> 8);
    s.face.clear(); // faces are made for one age and gender
    s.outfits.clear();
    for (const auto& p : s.look.parts) {
        if (p.category != "hair" && p.category != "face") s.outfits[cas::kEveryday].push_back(p);
    }
    if (age == 'p' || age == 'c') s.aspiration = 64;
    else if (s.aspiration == 64) s.aspiration = 0;
    rebuild_sim();
}

void CreateASim::set_gender(char gender)
{
    CasSim& s = sim();
    if (s.look.gender == gender) return;
    s.look.gender = gender;
    s.look = m_catalog.default_look(s.look.age, gender, s.look.skin_tone, s.hair_tone, m_seed >> 8);
    s.face.clear();
    s.outfits.clear();
    for (const auto& p : s.look.parts) {
        if (p.category != "hair" && p.category != "face") s.outfits[cas::kEveryday].push_back(p);
    }
    rebuild_sim();
}

void CreateASim::set_skin_tone(int tone)
{
    CasSim& s = sim();
    if (s.look.skin_tone == tone) return;
    s.look.skin_tone = tone;
    // The plain face is made for one tone.
    if (const CasPart* face = m_catalog.default_face(s.look.age, s.look.gender, tone)) {
        for (auto& p : s.look.parts) {
            if (p.category == "face") p.key = face->key;
        }
    }
    rebuild_sim();
}

void CreateASim::set_hair_tone(int tone)
{
    CasSim& s = sim();
    s.hair_tone = tone;
    for (auto& p : s.look.parts) {
        if (p.category != "hair") continue;
        if (const CasPart* part = m_catalog.find(p.key)) p.key = m_catalog.recolor(*part, tone)->key;
    }
    fill_hair_grid();
    rebuild_sim();
}

void CreateASim::put_on(uint32_t slot, const CasPart& part)
{
    CasSim& s = sim();
    auto& parts = s.look.parts;
    if (slot == cas::kHair) {
        std::erase_if(parts, [](const SimLook::Part& p) { return p.category == "hair"; });
        parts.push_back({"hair", part.key});
    } else {
        // A full outfit replaces a top and bottom; a top or bottom replaces a
        // full outfit, and finds its other half among the outfit's parts.
        auto& outfit = s.outfits[m_clothes_category];
        const std::string cat = slot == cas::kTop ? "top" : slot == cas::kBottom ? "bottom" : "body";
        if (slot == cas::kBody) {
            outfit.clear();
        } else {
            std::erase_if(outfit, [&](const SimLook::Part& p) { return p.category == "body" || p.category == cat; });
            const uint32_t other = slot == cas::kTop ? cas::kBottom : cas::kTop;
            const std::string other_cat = slot == cas::kTop ? "bottom" : "top";
            const bool has_other = std::any_of(outfit.begin(), outfit.end(), [&](const SimLook::Part& p) { return p.category == other_cat; });
            if (!has_other) {
                auto list = m_catalog.parts(other, s.look.age, s.look.gender, m_clothes_category);
                if (!list.empty()) outfit.push_back({other_cat, list.front()->key});
            }
        }
        outfit.push_back({cat, part.key});
        // The Sim shows the outfit being picked.
        std::erase_if(parts, [](const SimLook::Part& p) { return !worn_over_face(p.category); });
        parts.insert(parts.end(), outfit.begin(), outfit.end());
    }
    rebuild_sim();
    // The Sim looks over the new clothes.
    if (slot != cas::kHair) react(static_cast<size_t>(m_current), -1, false);
}

void CreateASim::set_zodiac(int sign)
{
    CasSim& s = sim();
    s.zodiac = std::clamp(sign, 0, 11);
    s.personality = kZodiac[static_cast<size_t>(s.zodiac)];
}

std::shared_ptr<const Animation> CreateASim::animation(const std::string& name)
{
    if (name.empty()) return nullptr;
    if (auto it = m_animations.find(name); it != m_animations.end()) return it->second;
    std::shared_ptr<const Animation> out;
    std::string error;
    if (auto data = m_resources.read(key_from_name(name, group_ids::Scenegraph, type_ids::Animation), error)) {
        if (auto a = Animation::parse(*data, error)) out = std::make_shared<const Animation>(std::move(*a));
    }
    m_animations[name] = out;
    return out;
}

float CreateASim::facing_yaw() const
{
    // Sims face +Y; turn to face the whole-body camera.
    const Camera& c = m_cameras[3][0];
    if (!c.found) return std::numbers::pi_v<float>;
    const gfx::Vec3 at = m_has_stand ? m_stand : m_podium;
    return std::atan2(-(c.eye.x - at.x), c.eye.y - at.y);
}

void CreateASim::rebuild_sim()
{
    build_visual(static_cast<size_t>(m_current));
}

void CreateASim::build_visual(size_t member)
{
    if (member >= m_household.size()) return;
    if (m_visuals.size() < m_household.size()) m_visuals.resize(m_household.size());
    Visual& v = m_visuals[member];
    std::string error;
    SimBuilder::Stats stats;
    SimRig rig;
    fit_overlays(m_household[member]);
    auto model = m_builder.build(m_household[member].look, error, &stats, &rig);
    if (v.model >= 0) m_scene.remove(v.model);
    v.model = -1;
    if (!model) {
        log::warn("Create a Sim: could not build the Sim: {}", error);
        return;
    }
    if (stats.missing_parts || stats.missing_textures) {
        log::debug("Create a Sim: Sim with {} parts, {} missing, {} textures missing", stats.parts, stats.missing_parts,
            stats.missing_textures);
    }
    v.model = m_scene.add(*model);
    v.mesh = *model;
    v.rig = std::move(rig);
    v.plain_positions.clear();
    v.plain_normals.clear();
    v.face_layout.clear();
    apply_face(v, m_household[member]);
    // Create a Sim's own breathing, where the age has one.
    v.idle = cas_animation(v.rig, v.rig.age == 'c' ? "idle-breatheLoop50" : "idle-breathe");
    // Toddlers sit on the floor in Create a Sim, with idles of their own.
    if (!v.idle && v.rig.age == 'p') v.idle = animation("p-idle-neutral-breatheLoop-CAS_anim");
    if (!v.idle) v.idle = animation(v.rig.idle_animation());
    v.phase = static_cast<float>(member) * 0.61f;
    v.seed = 0x9E3779B9u * static_cast<uint32_t>(member + 1);
    v.queue.clear();
    v.playing = nullptr;
    v.interrupt = false;
    v.next_idle = 0;
    v.portrait_due = true;
}

std::shared_ptr<const Animation> CreateASim::cas_animation(const SimRig& rig, std::string_view stem)
{
    const char g = rig.gender == 'f' ? 'f' : 'm';
    // Teens play the adults' Create a Sim idles: their own hold the hands
    // behind the back, which a teen's arms can't reach cleanly.
    const std::string ages = rig.age == 't' ? std::string("at") : std::string(1, rig.age);
    for (const char age : ages) {
        for (const std::string& name : {std::format("{}-cas-{}-{}_anim", age, stem, g), std::format("{}-cas-{}-{}-start_anim", age, stem, g),
                 std::format("{}-cas-{}_anim", age, stem)}) {
            if (auto a = animation(name)) return a;
        }
    }
    // Adults have Create a Sim juggles that start and stop only: in between,
    // the everyday juggle's loops.
    if (stem.starts_with("playful-juggle-loop")) {
        for (const char age : ages) {
            if (auto a = animation(std::format("{}-{}_anim", age, stem))) return a;
        }
    }
    return nullptr;
}

void CreateASim::queue_stems(Visual& v, std::initializer_list<const char*> stems)
{
    for (const char* stem : stems) {
        if (auto a = cas_animation(v.rig, stem)) v.queue.push_back(std::move(a));
    }
}

namespace {

uint32_t next_random(uint32_t& seed)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

// What a trait looks like, set high or low: the game's Create a Sim idles,
// one list for each, played in order (whichever the age has).
struct TraitIdles {
    std::initializer_list<const char*> high, low;
};
const TraitIdles kTraitIdles[5] = {
    {{"idle-neat"}, {"idle-sloppy"}},
    {{"idle-outgoing"}, {"idle-shy"}},
    {{"idle-active", "personality-active", "idle-active-charleston"}, {"idle-lazy"}},
    {{"playful-juggle-start", "playful-juggle-loopBasic", "playful-juggle-loopRound", "playful-juggle-stop"}, {"idle-serious", "personality-serious"}},
    {{"idle-nice", "personality-nice"}, {"idle-mean", "personality-mean"}},
};
// Idles that go with any personality, and looks at new clothes.
constexpr const char* kAnyIdles[] = {"idle-lookAround", "idle-stretch", "idle-checkNails", "idle-tapFoot", "idle-hair-lookUpA",
    "idle-hair-lookUpB", "idle-whoseWatching", "idle-soBored", "idle-musicInHead", "idle-rootTwist", "idle-toePivot",
    "idle-stiffLegRock", "idle-heelRock", "idle-groundKick", "idle-rubBack", "idle-rubKnee"};
constexpr const char* kClothesLooks[] = {"clothinChange-lookUpperBody", "clothingChange-sideStep", "lookBody-lookArm",
    "lookBody-lookBelly", "lookBody-lookChest", "lookBody-lookToe"};

// Between two poses: rotations by quaternion, positions in a line.
SimTransform blend(const SimTransform& a, const SimTransform& b, float k)
{
    auto quat = [](const SimTransform& t, float q[4]) {
        const auto& m = t.m;
        const float tr = m[0][0] + m[1][1] + m[2][2];
        if (tr > 0) {
            const float s = std::sqrt(tr + 1) * 2;
            q[3] = s / 4, q[0] = (m[2][1] - m[1][2]) / s, q[1] = (m[0][2] - m[2][0]) / s, q[2] = (m[1][0] - m[0][1]) / s;
        } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
            const float s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2;
            q[3] = (m[2][1] - m[1][2]) / s, q[0] = s / 4, q[1] = (m[0][1] + m[1][0]) / s, q[2] = (m[0][2] + m[2][0]) / s;
        } else if (m[1][1] > m[2][2]) {
            const float s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2;
            q[3] = (m[0][2] - m[2][0]) / s, q[0] = (m[0][1] + m[1][0]) / s, q[1] = s / 4, q[2] = (m[1][2] + m[2][1]) / s;
        } else {
            const float s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2;
            q[3] = (m[1][0] - m[0][1]) / s, q[0] = (m[0][2] + m[2][0]) / s, q[1] = (m[1][2] + m[2][1]) / s, q[2] = s / 4;
        }
    };
    float qa[4], qb[4];
    quat(a, qa);
    quat(b, qb);
    const float dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    const float sb = dot < 0 ? -k : k;
    float q[4], len = 0;
    for (int i = 0; i < 4; ++i) q[i] = qa[i] * (1 - k) + qb[i] * sb, len += q[i] * q[i];
    len = len > 0 ? 1 / std::sqrt(len) : 1;
    const float x = q[0] * len, y = q[1] * len, z = q[2] * len, w = q[3] * len;
    SimTransform out;
    out.m[0][0] = 1 - 2 * (y * y + z * z), out.m[0][1] = 2 * (x * y - z * w), out.m[0][2] = 2 * (x * z + y * w);
    out.m[1][0] = 2 * (x * y + z * w), out.m[1][1] = 1 - 2 * (x * x + z * z), out.m[1][2] = 2 * (y * z - x * w);
    out.m[2][0] = 2 * (x * z - y * w), out.m[2][1] = 2 * (y * z + x * w), out.m[2][2] = 1 - 2 * (x * x + y * y);
    for (int r = 0; r < 3; ++r) out.m[r][3] = a.m[r][3] * (1 - k) + b.m[r][3] * k;
    return out;
}

} // namespace

void CreateASim::react(size_t member, int trait, bool high)
{
    if (member >= m_visuals.size()) return;
    Visual& v = m_visuals[member];
    v.queue.clear();
    if (trait < 0) {
        std::vector<std::shared_ptr<const Animation>> found;
        for (const char* stem : kClothesLooks) {
            if (auto a = cas_animation(v.rig, stem)) found.push_back(std::move(a));
        }
        if (!found.empty()) v.queue.push_back(found[next_random(v.seed) % found.size()]);
    } else if (trait < 5) {
        queue_stems(v, high ? kTraitIdles[trait].high : kTraitIdles[trait].low);
    }
    // It starts now, fading out of whatever it was doing.
    v.interrupt = !v.queue.empty();
}

std::shared_ptr<CreateASim::FaceShape> CreateASim::load_face_geometry(const std::string& geometry, std::string& error)
{
    auto data = m_resources.read(key_from_name(geometry, group_ids::Scenegraph, sg::block::GeometryData), error);
    auto c = data ? sg::Collection::parse(*data, error) : std::nullopt;
    if (!c) return nullptr;
    auto shape = std::make_shared<FaceShape>();
    for (const sg::Block& b : c->blocks) {
        const sg::Primitive* last = nullptr;
        for (const sg::Primitive& p : b.primitives) {
            // Parts can share one set of vertices, each with its own triangles.
            if (last && last->positions == p.positions) {
                const auto first = static_cast<uint32_t>((shape->positions.size() - p.positions.size()) / 3);
                for (uint32_t i : p.indices) shape->indices.push_back(i + first);
                continue;
            }
            last = &p;
            const auto first = static_cast<uint32_t>(shape->positions.size() / 3);
            const bool normals = p.normals.size() == p.positions.size();
            shape->positions.insert(shape->positions.end(), p.positions.begin(), p.positions.end());
            if (normals) shape->normals.insert(shape->normals.end(), p.normals.begin(), p.normals.end());
            else shape->normals.resize(shape->positions.size(), 0.0f);
            for (uint32_t i : p.indices) shape->indices.push_back(i + first);
            shape->parts.push_back(p.positions.size() / 3);
        }
    }
    if (shape->positions.empty()) return nullptr;
    return shape;
}

std::shared_ptr<const CreateASim::FaceShape> CreateASim::face_shape(const std::string& archetype)
{
    if (auto it = m_face_shapes.find(archetype); it != m_face_shapes.end()) return it->second;
    // "amarchcmed_cmed" is drawn by "amarchcmed_tslocator_gmdc": the whole
    // face mesh (and teeth) in that archetype's shape, in one or more parts.
    const std::string geometry = archetype.substr(0, archetype.find('_')) + "_tslocator_gmdc";
    std::string error;
    auto shape = load_face_geometry(geometry, error);
    if (!shape) log::debug("Create a Sim: face {} unavailable: {}", archetype, error.empty() ? "no geometry" : error);
    return m_face_shapes[archetype] = shape;
}

namespace {

// For each vertex of `from`, the nearest vertex of `to`.
std::vector<uint32_t> nearest_vertices(const std::vector<float>& from, const std::vector<float>& to, float* mean_distance = nullptr)
{
    const size_t n = from.size() / 3, m = to.size() / 3;
    std::vector<uint32_t> out(n, 0);
    double total = 0;
    for (size_t i = 0; i < n; ++i) {
        float best = std::numeric_limits<float>::max();
        for (size_t j = 0; j < m; ++j) {
            float d = 0;
            for (size_t c = 0; c < 3; ++c) {
                const float t = from[i * 3 + c] - to[j * 3 + c];
                d += t * t;
            }
            if (d < best) best = d, out[i] = static_cast<uint32_t>(j);
        }
        total += std::sqrt(best);
    }
    if (mean_distance) *mean_distance = n ? static_cast<float>(total / static_cast<double>(n)) : 0.0f;
    return out;
}

// The nearest vertex can be the wrong one where vertices crowd together
// (closed lips, the teeth behind them): of the few nearest, each vertex takes
// the one whose neighbours match its own neighbours' best.
void settle_crowded(const std::vector<float>& positions, const std::vector<uint32_t>& indices, const std::vector<float>& target,
    const std::vector<uint32_t>& target_indices, std::vector<uint32_t>& to)
{
    const size_t n = positions.size() / 3, m = target.size() / 3;
    auto neighbours = [](const std::vector<uint32_t>& idx, size_t count) {
        std::vector<std::vector<uint32_t>> out(count);
        for (size_t k = 0; k + 2 < idx.size(); k += 3) {
            for (size_t a = 0; a < 3; ++a) {
                const uint32_t p = idx[k + a], q = idx[k + (a + 1) % 3];
                if (p < count && q < count) out[p].push_back(q), out[q].push_back(p);
            }
        }
        return out;
    };
    const auto mine = neighbours(indices, n), theirs = neighbours(target_indices, m);
    auto distance = [&](const float* p, uint32_t c) {
        float s = 0;
        for (size_t k = 0; k < 3; ++k) s += (p[k] - target[c * 3 + k]) * (p[k] - target[c * 3 + k]);
        return s;
    };
    // A vertex lying on exactly one of the target's stays with it (moving
    // those took an eye away); only where several lie together, or none,
    // is there a choice to make.
    std::vector<bool> settled(n, false);
    for (size_t i = 0; i < n; ++i) {
        size_t on = 0;
        for (size_t j = 0; j < m && on < 2; ++j) {
            if (distance(&positions[i * 3], static_cast<uint32_t>(j)) < 1e-8f) ++on;
        }
        settled[i] = on == 1;
    }
    constexpr size_t kNear = 8;
    for (int pass = 0; pass < 10; ++pass) {
        bool changed = false;
        for (size_t i = 0; i < n; ++i) {
            if (settled[i]) continue;
            // Where it should land: where its neighbours went, moved as far
            // as they moved (the shapes differ most around the mouth).
            float predicted[3] = {positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]};
            if (!mine[i].empty()) {
                float shift[3] = {0, 0, 0};
                for (uint32_t nb : mine[i]) {
                    for (size_t k = 0; k < 3; ++k) shift[k] += target[to[nb] * 3 + k] - positions[nb * 3 + k];
                }
                for (size_t k = 0; k < 3; ++k) predicted[k] += shift[k] / static_cast<float>(mine[i].size());
            }
            std::vector<std::pair<float, uint32_t>> d;
            d.reserve(m);
            for (size_t j = 0; j < m; ++j) d.push_back({distance(predicted, static_cast<uint32_t>(j)), static_cast<uint32_t>(j)});
            const size_t k = std::min(kNear, d.size());
            std::partial_sort(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(k), d.end());
            std::vector<uint32_t> candidates;
            for (size_t j = 0; j < k; ++j) candidates.push_back(d[j].second);
            for (uint32_t nb : mine[i]) {
                candidates.insert(candidates.end(), theirs[to[nb]].begin(), theirs[to[nb]].end());
            }
            // Most neighbours agreeing, then nearest to where it should land.
            size_t best_score = 0;
            float best_distance = std::numeric_limits<float>::max();
            uint32_t best = to[i];
            for (uint32_t c : candidates) {
                size_t score = 0;
                for (uint32_t nb : mine[i]) {
                    if (std::find(theirs[c].begin(), theirs[c].end(), to[nb]) != theirs[c].end()) ++score;
                }
                const float dist = distance(predicted, c);
                if (score > best_score || (score == best_score && dist < best_distance)) best_score = score, best_distance = dist, best = c;
            }
            changed |= to[i] != best;
            to[i] = best;
        }
        if (!changed) break;
    }
}

bool same_triangles(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    if (a.size() != b.size()) return false;
    auto set_of = [](const std::vector<uint32_t>& idx) {
        std::vector<std::array<uint32_t, 3>> t;
        for (size_t k = 0; k + 2 < idx.size(); k += 3) {
            std::array<uint32_t, 3> tri{idx[k], idx[k + 1], idx[k + 2]};
            std::sort(tri.begin(), tri.end());
            t.push_back(tri);
        }
        std::sort(t.begin(), t.end());
        return t;
    };
    return set_of(a) == set_of(b);
}

} // namespace

namespace {

// The vertex of `positions` at `p` (within a hair's breadth), -1 if none:
// the game's shapes copy the plain face's vertices where they don't move them.
int32_t vertex_at(const std::vector<float>& positions, const float* p)
{
    constexpr float kNear = 2e-5f * 2e-5f;
    float best = kNear;
    int32_t out = -1;
    for (size_t j = 0; j + 2 < positions.size(); j += 3) {
        const float dx = positions[j] - p[0], dy = positions[j + 1] - p[1], dz = positions[j + 2] - p[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < best) best = d, out = static_cast<int32_t>(j / 3);
    }
    return out;
}

// The most voted-for value of each entry; -1 for none.
std::vector<int32_t> winners(const std::vector<std::unordered_map<int32_t, int>>& votes)
{
    std::vector<int32_t> out(votes.size(), -1);
    for (size_t i = 0; i < votes.size(); ++i) {
        int best = 0;
        for (const auto& [to, n] : votes[i]) {
            if (n > best || (n == best && to < out[i])) best = n, out[i] = to;
        }
    }
    return out;
}

// Fills in a partial vertex map between two orders of one mesh from its
// triangles: an unplaced vertex goes where its placed neighbours' images
// share a neighbour, the nearest to `hint` where several do.
void complete_map(const std::vector<uint32_t>& from_indices, size_t from_n, const std::vector<uint32_t>& to_indices, size_t to_n,
    const std::vector<float>& from_positions, const std::vector<float>& to_positions, std::vector<int32_t>& map)
{
    auto neighbours = [](const std::vector<uint32_t>& idx, size_t count) {
        std::vector<std::vector<uint32_t>> out(count);
        for (size_t k = 0; k + 2 < idx.size(); k += 3) {
            for (size_t a = 0; a < 3; ++a) {
                const uint32_t p = idx[k + a], q = idx[k + (a + 1) % 3];
                if (p >= count || q >= count) continue;
                if (std::find(out[p].begin(), out[p].end(), q) == out[p].end()) out[p].push_back(q);
                if (std::find(out[q].begin(), out[q].end(), p) == out[q].end()) out[q].push_back(p);
            }
        }
        return out;
    };
    const auto mine = neighbours(from_indices, from_n), theirs = neighbours(to_indices, to_n);
    std::vector<bool> used(to_n, false);
    for (int32_t a : map) {
        if (a >= 0 && static_cast<size_t>(a) < to_n) used[static_cast<size_t>(a)] = true;
    }
    // Surest first: vertices with two placed neighbours, then one.
    for (int pass = 0; pass < 128; ++pass) {
        const int need = pass < 64 ? 2 : 1;
        bool changed = false;
        for (size_t j = 0; j < from_n && j < map.size(); ++j) {
            if (map[j] >= 0) continue;
            std::unordered_map<uint32_t, int> score;
            int placed = 0;
            for (uint32_t nb : mine[j]) {
                if (map[nb] < 0) continue;
                ++placed;
                for (uint32_t c : theirs[static_cast<size_t>(map[nb])]) {
                    if (!used[c]) ++score[c];
                }
            }
            if (placed < need) continue;
            int best = 0;
            float best_d = std::numeric_limits<float>::max();
            int32_t pick = -1;
            for (const auto& [c, n] : score) {
                float d = 0;
                for (size_t k = 0; k < 3; ++k) d += (from_positions[j * 3 + k] - to_positions[c * 3 + k]) * (from_positions[j * 3 + k] - to_positions[c * 3 + k]);
                if (n > best || (n == best && d < best_d)) best = n, best_d = d, pick = static_cast<int32_t>(c);
            }
            if (pick < 0 || best < std::min(placed, 2)) continue;
            map[j] = pick;
            used[static_cast<size_t>(pick)] = true;
            changed = true;
        }
        if (!changed && pass < 64) pass = 63;
        else if (!changed) break;
    }
    // Any left: the nearest free vertex.
    for (size_t j = 0; j < from_n && j < map.size(); ++j) {
        if (map[j] >= 0) continue;
        float best = std::numeric_limits<float>::max();
        for (size_t c = 0; c < to_n; ++c) {
            if (used[c]) continue;
            float d = 0;
            for (size_t k = 0; k < 3; ++k) d += (from_positions[j * 3 + k] - to_positions[c * 3 + k]) * (from_positions[j * 3 + k] - to_positions[c * 3 + k]);
            if (d < best) best = d, map[j] = static_cast<int32_t>(c);
        }
        if (map[j] >= 0) used[static_cast<size_t>(map[j])] = true;
    }
}

} // namespace

bool CreateASim::prepare_layout()
{
    if (m_layout_tried) return !m_layout.empty();
    m_layout_tried = true;
    const auto men = face_shape("amarchbase_base");
    const auto women = face_shape("afarchbase_base");
    if (!men || !women) return false;
    if (m_face_modifiers.empty()) load_face_modifiers();
    // The modifiers' shapes, by vertex order: the plain women's face with a
    // part of it moved.
    std::vector<std::shared_ptr<FaceShape>> shapes;
    for (const FaceModifier& m : m_face_modifiers) {
        std::string error;
        if (auto g = load_face_geometry(m.geometry, error)) shapes.push_back(std::move(g));
    }
    const size_t n = men->positions.size() / 3;
    // The women's plain face into the layout: each of its vertices is where
    // the modifiers in the layout's order have it, wherever they leave it be.
    std::vector<std::unordered_map<int32_t, int>> votes(women->positions.size() / 3);
    for (const auto& g : shapes) {
        if (g->indices != men->indices) continue;
        for (size_t i = 0; i < g->positions.size() / 3; ++i) {
            const int32_t j = vertex_at(women->positions, &g->positions[i * 3]);
            if (j >= 0) ++votes[static_cast<size_t>(j)][static_cast<int32_t>(i)];
        }
    }
    std::vector<int32_t> women_map = winners(votes);
    log::debug("Create a Sim: {} of the plain face's vertices found in the modifiers", std::count_if(women_map.begin(), women_map.end(), [](int32_t a) { return a >= 0; }));
    complete_map(women->indices, women->positions.size() / 3, men->indices, men->positions.size() / 3, women->positions, men->positions, women_map);
    m_layout_plain.assign(n * 3, 0.0f);
    std::vector<bool> filled(n, false);
    size_t mapped = 0;
    for (size_t j = 0; j < women_map.size(); ++j) {
        const int32_t a = women_map[j];
        if (a < 0 || static_cast<size_t>(a) >= n) continue;
        for (size_t c = 0; c < 3; ++c) m_layout_plain[static_cast<size_t>(a) * 3 + c] = women->positions[j * 3 + c];
        if (!filled[static_cast<size_t>(a)]) ++mapped;
        filled[static_cast<size_t>(a)] = true;
    }
    if (mapped < n) {
        log::info("Create a Sim: face sculpting unavailable ({} of {} vertices placed)", mapped, n);
        return false;
    }
    m_layout = men->indices;
    m_layout_maps.push_back({women->indices, std::move(women_map)});
    // The other orders the modifiers come in, the same way.
    std::vector<std::vector<uint32_t>> orders;
    for (const auto& g : shapes) {
        if (g->indices == m_layout || std::find(orders.begin(), orders.end(), g->indices) != orders.end()) continue;
        orders.push_back(g->indices);
        std::vector<std::unordered_map<int32_t, int>> v(g->positions.size() / 3);
        for (const auto& h : shapes) {
            if (h->indices != g->indices) continue;
            for (size_t i = 0; i < h->positions.size() / 3; ++i) {
                const int32_t a = vertex_at(m_layout_plain, &h->positions[i * 3]);
                if (a >= 0) ++v[i][a];
            }
        }
        std::vector<int32_t> map = winners(v);
        complete_map(g->indices, g->positions.size() / 3, m_layout, n, g->positions, m_layout_plain, map);
        m_layout_maps.push_back({g->indices, std::move(map)});
    }
    log::info("Create a Sim: face layout of {} vertices, {} other vertex orders", n, m_layout_maps.size());
    return true;
}

const std::vector<int32_t>* CreateASim::to_layout(const FaceShape& shape)
{
    if (!prepare_layout()) return nullptr;
    static const std::vector<int32_t> kNone;
    if (shape.indices == m_layout) {
        static std::vector<int32_t> identity;
        if (identity.size() != shape.positions.size() / 3) {
            identity.resize(shape.positions.size() / 3);
            for (size_t i = 0; i < identity.size(); ++i) identity[i] = static_cast<int32_t>(i);
        }
        return &identity;
    }
    for (const auto& [order, map] : m_layout_maps) {
        if (order == shape.indices && map.size() == shape.positions.size() / 3) return &map;
    }
    return nullptr;
}

void CreateASim::load_face_modifiers()
{
    // Property sets of their own type, each naming its shape through its
    // resource list: a shape, whose mesh is "<name>_tslocator_gmnd".
    constexpr uint32_t kFaceModifier = 0x0C93E3DE;
    m_face_modifiers.clear();
    for (const ResourceKey& key : m_resources.keys_of_type(kFaceModifier)) {
        std::string error;
        auto data = m_resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        const std::string* name = props->get("name");
        if (!type || *type != "facemodifier" || !name || name->empty()) continue;
        FaceModifier m;
        m.name = *name;
        m.group = props->get_u32("groupindex").value_or(0);
        m.ages = props->get_u32("age").value_or(0xFF);
        m.images[0] = props->get_u32("image0id").value_or(0);
        m.images[1] = props->get_u32("image1id").value_or(0);
        auto number = [&](const char* k, float fallback) {
            const std::string* v = props->get(k);
            return v ? std::strtof(v->c_str(), nullptr) : fallback;
        };
        m.limits[0] = number("negativelimit", -1.5f);
        m.limits[1] = number("positivelimit", 1.5f);
        m.scales[0] = number("negativescale", 1.0f);
        m.scales[1] = number("positivescale", 1.0f);
        auto list = m_resources.read(ResourceKey{type_ids::ResourceKeyList, key.group, key.instance, key.instance_high}, error);
        if (!list || list->size() < 28) continue;
        ResourceKey shape{};
        std::memcpy(&shape.type, list->data() + 12, 4);
        std::memcpy(&shape.group, list->data() + 16, 4);
        std::memcpy(&shape.instance, list->data() + 20, 4);
        std::memcpy(&shape.instance_high, list->data() + 24, 4);
        auto shpe = m_resources.read(shape, error);
        if (!shpe) continue;
        const std::string text(shpe->begin(), shpe->end());
        const size_t end = text.find("_tslocator_gmnd");
        if (end == std::string::npos) continue;
        size_t begin = end;
        while (begin > 0 && (std::isalnum(static_cast<unsigned char>(text[begin - 1])) || text[begin - 1] == '_')) --begin;
        m.geometry = text.substr(begin, end - begin) + "_tslocator_gmdc";
        m_face_modifiers.push_back(std::move(m));
    }
    std::sort(m_face_modifiers.begin(), m_face_modifiers.end(), [](const FaceModifier& a, const FaceModifier& b) {
        return a.group != b.group ? a.group < b.group : a.name < b.name;
    });
    log::info("Create a Sim: {} face modifiers", m_face_modifiers.size());
}

CreateASim::FaceModifier* CreateASim::face_modifier(const std::string& name, char age)
{
    if (m_face_modifiers.empty()) load_face_modifiers();
    for (FaceModifier& m : m_face_modifiers) {
        if (m.name == name && (m.ages & age_flag(age))) return &m;
    }
    return nullptr;
}

const std::vector<float>* CreateASim::modifier_delta(FaceModifier& m)
{
    if (m.tried) return m.delta.empty() ? nullptr : &m.delta;
    m.tried = true;
    if (!prepare_layout()) return nullptr;
    std::string error;
    auto g = load_face_geometry(m.geometry, error);
    const auto* map = g ? to_layout(*g) : nullptr;
    if (!map) {
        log::debug("Create a Sim: face modifier {} doesn't fit the layout", m.name);
        return nullptr;
    }
    m.delta.assign(m_layout_plain.size(), 0.0f);
    for (size_t i = 0; i < map->size(); ++i) {
        const int32_t a = (*map)[i];
        if (a < 0) continue;
        for (size_t c = 0; c < 3; ++c) m.delta[static_cast<size_t>(a) * 3 + c] = g->positions[i * 3 + c] - m_layout_plain[static_cast<size_t>(a) * 3 + c];
    }
    return &m.delta;
}

bool CreateASim::face_usable(const std::string& archetype)
{
    if (auto it = m_face_usable.find(archetype); it != m_face_usable.end()) return it->second;
    const size_t arch = archetype.find("arch");
    bool usable = false;
    if (arch != std::string::npos) {
        const auto shape = face_shape(archetype);
        const auto base = face_shape(archetype.substr(0, arch + 4) + "base_base");
        usable = shape && base && shape->positions.size() == base->positions.size() &&
                 (same_triangles(shape->indices, base->indices) || (to_layout(*shape) && to_layout(*base)));
    }
    return m_face_usable[archetype] = usable;
}

const std::vector<float>* CreateASim::laid_shape(const std::string& archetype)
{
    if (auto it = m_laid_shapes.find(archetype); it != m_laid_shapes.end()) return it->second.empty() ? nullptr : &it->second;
    std::vector<float>& out = m_laid_shapes[archetype];
    const auto shape = face_shape(archetype);
    const auto* map = shape ? to_layout(*shape) : nullptr;
    if (!map) return nullptr;
    out = m_layout_plain;
    for (size_t k = 0; k < map->size(); ++k) {
        const int32_t a = (*map)[k];
        if (a < 0) continue;
        for (size_t c = 0; c < 3; ++c) out[static_cast<size_t>(a) * 3 + c] = shape->positions[k * 3 + c];
    }
    return &out;
}

const std::vector<float>& CreateASim::region_weights(int region)
{
    static const std::vector<float> kNone;
    if (region < 1 || region > 5 || !prepare_layout()) return kNone;
    std::vector<float>& w = m_region_weights[static_cast<size_t>(region)];
    if (m_region_tried[static_cast<size_t>(region)]) return w;
    m_region_tried[static_cast<size_t>(region)] = true;
    // The game's masks for each region (as its layouts name them): pieces of
    // the plain face whose vertices carry how much the region moves them.
    static const std::array<std::vector<const char*>, 6> kMasks{{
        {}, {"uuMaskBrow"}, {"uuMaskEyes", "uuMaskCheekbones"}, {"uuMaskNose"}, {"uuMaskMouth", "uuMaskCheeks"}, {"uuMaskJaw"}}};
    w.assign(m_layout_plain.size() / 3, 0.0f);
    for (const char* mask : kMasks[static_cast<size_t>(region)]) {
        std::string error;
        auto data = m_resources.read(key_from_name(std::string(mask) + "_tslocator_gmdc", group_ids::Scenegraph, sg::block::GeometryData), error);
        auto c = data ? sg::Collection::parse(*data, error) : std::nullopt;
        if (!c) continue;
        for (const sg::Block& b : c->blocks) {
            for (const sg::Primitive& p : b.primitives) {
                // Each vertex of the face takes the weight of the mask's
                // vertex on it (the mask is cut from the plain face).
                const size_t n = p.positions.size() / 3;
                for (size_t j = 0; j < w.size(); ++j) {
                    float best = 0.003f * 0.003f;
                    int64_t at = -1;
                    for (size_t i = 0; i < n; ++i) {
                        float d = 0;
                        for (size_t k = 0; k < 3; ++k) d += (p.positions[i * 3 + k] - m_layout_plain[j * 3 + k]) * (p.positions[i * 3 + k] - m_layout_plain[j * 3 + k]);
                        if (d < best) best = d, at = static_cast<int64_t>(i);
                    }
                    if (at < 0) continue;
                    const float weight = p.alphas.size() == n ? std::clamp(p.alphas[static_cast<size_t>(at)], 0.0f, 1.0f) : 1.0f;
                    w[j] = std::max(w[j], weight);
                }
            }
        }
    }
    log::debug("Create a Sim: face region {} moves {} vertices ({} fully)", region, std::count_if(w.begin(), w.end(), [](float x) { return x > 0; }),
        std::count_if(w.begin(), w.end(), [](float x) { return x >= 0.999f; }));
    return w;
}

bool CreateASim::apply_face(Visual& v, const CasSim& s)
{
    // The face meshes as built, kept to shape again from.
    for (size_t m = 0; m < v.mesh.meshes.size() && m < v.rig.meshes.size(); ++m) {
        if (v.mesh.meshes[m].part != "face" || v.rig.meshes[m].positions.empty()) continue;
        if (!v.plain_positions.contains(m)) {
            v.plain_positions[m] = v.rig.meshes[m].positions;
            v.plain_normals[m] = v.rig.meshes[m].normals;
        } else {
            v.rig.meshes[m].positions = v.plain_positions[m];
            v.rig.meshes[m].normals = v.plain_normals[m];
        }
    }
    const bool sculpted = std::any_of(s.sculpt.begin(), s.sculpt.end(), [](const auto& kv) { return kv.second != 0; });
    const bool regioned = std::any_of(s.regions.begin(), s.regions.end(), [](const std::string& r) { return !r.empty(); });
    if (s.face.empty() && !sculpted && !regioned) return true;
    if (!prepare_layout()) return false;

    // Each archetype comes with the plain face it was made from (afarchbase
    // for adult women): the Sim's face mesh is that one, with its vertices
    // split along the texture's seams.
    const char age = v.rig.age ? v.rig.age : 'a';
    const char gender = v.rig.gender == 'm' ? 'm' : 'f';
    const size_t arch = s.face.find("arch");
    const std::string base_name =
        arch == std::string::npos ? std::format("{}{}archbase_base", age, gender) : s.face.substr(0, arch + 4) + "base_base";
    const auto base = face_shape(base_name);
    const auto* base_map = base ? to_layout(*base) : nullptr;
    const std::vector<float>* whole = laid_shape(arch == std::string::npos ? base_name : s.face);
    if (!base || !base_map || !whole) {
        log::debug("Create a Sim: can't shape a face on {}", base_name);
        return false;
    }
    // The archetype, then each region's over it, then the sliders.
    std::vector<float> laid = *whole;
    for (int r = 1; r <= 5; ++r) {
        const std::string& name = s.regions[static_cast<size_t>(r)];
        const std::vector<float>* part = name.empty() ? nullptr : laid_shape(name);
        if (!part) continue;
        const std::vector<float>& w = region_weights(r);
        for (size_t a = 0; a < w.size(); ++a) {
            if (w[a] <= 0) continue;
            for (size_t c = 0; c < 3; ++c) laid[a * 3 + c] += w[a] * ((*part)[a * 3 + c] - laid[a * 3 + c]);
        }
    }
    for (const auto& [name, value] : s.sculpt) {
        if (value == 0) continue;
        FaceModifier* m = face_modifier(name, age);
        const std::vector<float>* delta = m ? modifier_delta(*m) : nullptr;
        if (!delta) continue;
        const float w = value < 0 ? value * -m->limits[0] * m->scales[0] : value * m->limits[1] * m->scales[1];
        for (size_t i = 0; i < laid.size(); ++i) laid[i] += (*delta)[i] * w;
    }
    // Smooth normals for the new shape, across the texture's seams.
    std::vector<float> normals(laid.size(), 0.0f);
    for (size_t t = 0; t + 2 < m_layout.size(); t += 3) {
        const float* p0 = &laid[m_layout[t] * 3];
        const float* p1 = &laid[m_layout[t + 1] * 3];
        const float* p2 = &laid[m_layout[t + 2] * 3];
        const float e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const float e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        for (size_t k = 0; k < 3; ++k) {
            for (size_t c = 0; c < 3; ++c) normals[m_layout[t + k] * 3 + c] += n[c];
        }
    }
    bool applied = false;
    for (auto& [m, plain] : v.plain_positions) {
        SimRig::Mesh& rig = v.rig.meshes[m];
        auto it = v.face_layout.find(m);
        if (it == v.face_layout.end()) {
            // Where each vertex is on the plain face, once.
            float off = 0;
            auto to_base = nearest_vertices(plain, base->positions, &off);
            std::vector<int32_t> map;
            if (off <= 0.002f) {
                settle_crowded(plain, v.mesh.meshes[m].indices, base->positions, base->indices, to_base);
                for (uint32_t j : to_base) map.push_back(j < base_map->size() ? (*base_map)[j] : -1);
            }
            it = v.face_layout.emplace(m, std::move(map)).first;
        }
        const std::vector<int32_t>& map = it->second;
        if (map.size() != rig.positions.size() / 3) continue; // a head this face wasn't made for
        const bool with_normals = rig.normals.size() == rig.positions.size();
        for (size_t i = 0; i < map.size(); ++i) {
            if (map[i] < 0) continue;
            const size_t at = static_cast<size_t>(map[i]) * 3;
            const float* n = &normals[at];
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (size_t c = 0; c < 3; ++c) {
                rig.positions[i * 3 + c] = laid[at + c];
                if (with_normals && len > 0) rig.normals[i * 3 + c] = n[c] / len;
            }
        }
        applied = true;
    }
    if (!applied) log::debug("Create a Sim: face {} doesn't fit this head", s.face);
    return applied;
}

void CreateASim::pose(size_t member, float yaw, const gfx::Vec3& at, float time, std::vector<gfx::ModelInstance>& out)
{
    if (member >= m_visuals.size() || member >= m_household.size()) return;
    Visual& v = m_visuals[member];
    if (v.model < 0) return;
    if (m_reshape_due && member == static_cast<size_t>(m_current)) {
        // A slider moved: the face shaped again, skinned below.
        m_reshape_due = false;
        apply_face(v, m_household[member]);
    }
    const gfx::Mat4 placed = gfx::Mat4::translation(at.x, at.y, at.z) * gfx::Mat4::rotation_z(yaw);
    out.push_back({v.model, gfx::Mat4::game_to_view() * placed});
    if (v.rig.skeleton.bones.empty()) return;

    // Now and then, a Create a Sim idle: mostly one that shows the Sim's
    // strongest trait, sometimes one any Sim does.
    constexpr float kFade = 0.35f;
    auto start = [&](std::shared_ptr<const Animation> next) {
        if (!v.last.empty()) v.held = v.last, v.fade_from = time;
        if (next) log::debug("Create a Sim: member {} plays {}", member, next->name);
        v.playing = std::move(next);
        v.started = time;
    };
    if (v.interrupt) {
        v.interrupt = false;
        v.playing = nullptr;
    }
    // Close up on the face, the Sim just breathes: a stretch or a juggle
    // would take its face out of the shot.
    if (m_editing_sim && member == static_cast<size_t>(m_current) && m_zoom_goal > 0.5f) {
        v.queue.clear();
        if (v.playing) start(nullptr);
        v.next_idle = 0;
    }
    if (v.playing && v.playing->duration_ticks > 0 && time - v.started >= v.playing->seconds()) start(nullptr);
    const bool calm = m_editing_sim && member == static_cast<size_t>(m_current) && m_zoom_goal > 0.5f;
    if (!calm && !v.playing && v.queue.empty()) {
        if (v.next_idle <= 0) {
            v.next_idle = time + 4.0f + static_cast<float>(next_random(v.seed) % 5000) / 1000.0f + v.phase;
        } else if (time >= v.next_idle) {
            v.next_idle = 0;
            const auto& p = m_household[member].personality;
            std::vector<std::pair<int, bool>> strong; // trait, high
            for (int t = 0; t < 5; ++t) {
                const int value = p[static_cast<size_t>(t)];
                if (value >= 7 || value <= 3) strong.push_back({t, value >= 7});
            }
            if (!strong.empty() && next_random(v.seed) % 3 != 0) {
                const auto [t, high] = strong[next_random(v.seed) % strong.size()];
                queue_stems(v, high ? kTraitIdles[t].high : kTraitIdles[t].low);
            }
            if (v.queue.empty()) {
                std::vector<std::shared_ptr<const Animation>> found;
                for (const char* stem : kAnyIdles) {
                    if (auto a = cas_animation(v.rig, stem)) found.push_back(std::move(a));
                }
                if (v.rig.age == 'p') {
                    for (const char* name : {"p-idle-sitting-swayKnees-CAS_anim", "p-idle-sitting-pickNose-CAS_anim",
                             "p-idle-sitting-grabFeet-CAS_anim", "p-idle-sitting-chewHand-CAS_anim"}) {
                        if (auto a = animation(name)) found.push_back(std::move(a));
                    }
                }
                if (!found.empty()) v.queue.push_back(found[next_random(v.seed) % found.size()]);
            }
        }
    }
    if (!v.playing && !v.queue.empty()) {
        start(v.queue.front());
        v.queue.erase(v.queue.begin());
        v.next_idle = 0; // the next one is timed from when these end
    }

    const Animation* anim = v.playing ? layered(*v.playing, v.idle.get()) : v.idle.get();
    if (!anim || anim->duration_ticks <= 0) return;
    const double length = std::max(anim->seconds(), 1e-3f);
    const double into = v.playing ? std::min<double>(time - v.started, length) : std::fmod(static_cast<double>(time + v.phase), length);
    const float tick = static_cast<float>(into / Animation::kSecondsPerTick);
    std::vector<SimTransform> world = pose_skeleton(v.rig.skeleton, *anim, tick);
    if (v.fade_from >= 0 && v.held.size() == world.size()) {
        const float k = (time - v.fade_from) / kFade;
        if (k >= 1) {
            v.fade_from = -1;
        } else {
            const float s = k * k * (3 - 2 * k);
            for (size_t i = 0; i < world.size(); ++i) world[i] = blend(v.held[i], world[i], s);
        }
    }
    v.last = world;
    const auto by_bone = joint_transforms(v.rig.skeleton, world);
    for (size_t m = 0; m < v.mesh.meshes.size() && m < v.rig.meshes.size(); ++m) {
        if (v.rig.meshes[m].positions.empty()) continue;
        skin_sim_mesh(v.rig.meshes[m], by_bone, v.mesh.meshes[m]);
        m_scene.update_vertices(v.model, m, v.mesh.meshes[m].vertices);
    }
    show_props(v, tick, world, placed, out);
}

const CreateASim::PropSource* CreateASim::prop_source(const std::string& resource)
{
    if (auto it = m_prop_sources.find(resource); it != m_prop_sources.end()) return it->second.get();
    std::shared_ptr<PropSource> s = std::make_shared<PropSource>();
    std::string error;
    if (auto d = m_resources.read(key_from_name(resource + "_cres", group_ids::Scenegraph, type_ids::ScenegraphCres), error)) {
        if (auto c = sg::Collection::parse(*d, error)) s->skeleton = SimSkeleton::from(*c);
    }
    s->rest = m_models.load(resource + "_cres", error);
    if (!s->rest && s->skeleton.bones.empty()) {
        log::debug("Create a Sim: no {} to show ({})", resource, error);
        s.reset();
    }
    return m_prop_sources.emplace(resource, std::move(s)).first->second.get();
}

void CreateASim::drop_props(Visual& v)
{
    for (auto& [name, p] : v.props) {
        if (p.model >= 0) m_scene.remove(p.model);
    }
    v.props.clear();
}

void CreateASim::show_props(Visual& v, float tick, const std::vector<SimTransform>& world, const gfx::Mat4& placed,
    std::vector<gfx::ModelInstance>& out)
{
    if (!v.playing) return;
    const Animation& a = *v.playing;
    std::string name = a.name;
    if (name.ends_with("_anim")) name.resize(name.size() - 5);
    if (name.size() < 3 || name[1] != '-') return;
    const char age = name[0];
    const std::string rest = name.substr(2); // "cas-idle-mean-f"
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    auto matrix = [](const SimTransform& t) {
        gfx::Mat4 m;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) m.m[c * 4 + r] = t.m[r][c];
        }
        return m;
    };
    // The adults' animations, that teens play too, place things for the
    // adults' size: on a teen, all of it (the objects too) a little smaller.
    gfx::Mat4 sized;
    if (!name.starts_with("t-") && !name.starts_with("t2")) {
        const float k = v.rig.skeleton.scale;
        sized.m[0] = sized.m[5] = sized.m[10] = k;
    }
    // An object's own animation, by the name an event gives or the ones the
    // game pairs with this idle; the first that exists (the events sometimes
    // name the other gender's, or a "book2" there is no such animation for).
    auto object_animation = [&](std::vector<std::string> names) -> std::shared_ptr<const Animation> {
        std::vector<std::string> tried;
        for (const std::string& n : names) {
            if (n.empty()) continue;
            std::string b = n;
            if (const size_t at = b.find("book2"); at != std::string::npos) b.replace(at, 5, "book");
            std::string g = b;
            if (const size_t at = g.find("-f-"); at != std::string::npos) g.replace(at, 3, "-m-");
            else if (const size_t at2 = g.find("-m-"); at2 != std::string::npos) g.replace(at2, 3, "-f-");
            if (g.ends_with("-f")) g.back() = 'm';
            else if (g.ends_with("-m")) g.back() = 'f';
            for (const std::string& c : {n, b, g}) {
                if (auto found = animation(c + "_anim")) return found;
            }
        }
        return nullptr;
    };
    // Poses a prop with `anim` at `at` (ticks into it) and draws it at `where`.
    auto draw = [&](const std::string& key, const std::string& resource, const Animation* anim, float at, const gfx::Mat4& where) {
        const PropSource* src = prop_source(resource);
        if (!src || !src->rest) return;
        auto it = v.props.find(key);
        if (it == v.props.end()) {
            Visual::Prop p;
            p.posed = *src->rest;
            p.model = m_scene.add(p.posed);
            it = v.props.emplace(key, std::move(p)).first;
        }
        Visual::Prop& p = it->second;
        if (anim && !src->skeleton.bones.empty()) {
            const auto deltas = object_joint_deltas(src->skeleton, *anim, std::max(at, 0.0f));
            for (size_t m = 0; m < p.posed.meshes.size() && m < src->rest->meshes.size(); ++m) {
                if (src->rest->meshes[m].joints.empty()) continue;
                pose_object_mesh(src->rest->meshes[m], deltas, p.posed.meshes[m]);
                m_scene.update_vertices(p.model, m, p.posed.meshes[m].vertices);
            }
        }
        out.push_back({p.model, gfx::Mat4::game_to_view() * where});
    };

    // Snapped objects: the idle's events, replayed up to now, say what is
    // out ("book1:__teddyBear__": the "book1" copy of a teddy bear) and
    // where: in the Sim's hand, or at its feet moving by its own animation
    // (tossed in from above, put away), or gone ("Oblivion").
    struct Snap {
        std::string resource, bone, pose;
        float since = 0;
        bool shown = false;
    };
    std::map<std::string, Snap> snaps;
    bool balls = false, appear = false;
    for (const AnimationEvent& e : a.events) {
        if (e.type != 1005) continue;
        if (lower(e.value("comment")).find("appear balls") != std::string::npos) {
            appear = true;
            if (e.tick <= tick) balls = true;
            continue;
        }
        if (e.tick > tick) continue;
        const std::string root = e.value("snapObjectRoot");
        const size_t colon = root.find(':');
        if (colon == std::string::npos) continue;
        Snap& s = snaps[lower(root.substr(0, colon))];
        std::string resource = root.substr(colon + 1);
        while (!resource.empty() && resource.front() == '_') resource.erase(resource.begin());
        while (!resource.empty() && resource.back() == '_') resource.pop_back();
        const std::string slot = e.value("snapTargetSlot");
        const size_t on = slot.find(':');
        if (on == std::string::npos || resource.empty()) {
            s.shown = false;
            continue;
        }
        std::string bone = slot.substr(on + 1);
        while (!bone.empty() && bone.front() == '_') bone.erase(bone.begin());
        while (!bone.empty() && bone.back() == '_') bone.pop_back();
        bone = lower(bone);
        s.resource = resource;
        s.bone = bone == "auskel" || bone == "tuskel" ? std::string() : bone;
        s.pose = e.value("snapObjectPose");
        s.since = e.tick;
        s.shown = true;
    }
    std::set<std::string> drawn;
    for (const auto& [copy, s] : snaps) {
        if (!s.shown) continue;
        const std::string o2 = std::format("o2{}-", age);
        std::shared_ptr<const Animation> anim;
        if (!s.pose.empty()) {
            anim = object_animation({s.pose});
        } else {
            // In hand: the animation the game plays on the object alongside
            // this one ("o2a-cas-idle-mean-f-inHands", "o2a-book-cas-idle-serious-f").
            anim = object_animation({o2 + rest + "-inHands", o2 + copy + "-" + rest, o2 + lower(s.resource) + "-" + rest});
        }
        gfx::Mat4 where = placed * sized;
        if (!s.bone.empty()) {
            const int bone = v.rig.skeleton.find(s.bone);
            if (bone < 0 || static_cast<size_t>(bone) >= world.size()) continue;
            where = placed * matrix(world[static_cast<size_t>(bone)]);
        }
        // One of each object at a time: a copy put away as the other comes
        // out shares its model.
        if (!drawn.insert(s.resource).second) continue;
        draw(s.resource, s.resource, anim.get(), tick - s.since, where);
    }

    // Juggling: three balls, each on a slot of the rig the juggle's own
    // object animation moves, from when they appear until the juggle ends.
    if (name.find("playful-juggle") != std::string::npos && (balls || !appear)) {
        std::string stem = rest;
        if (stem.starts_with("cas-")) stem.erase(0, 4);
        if (stem.ends_with("-f") || stem.ends_with("-m")) stem.resize(stem.size() - 2);
        auto rig_anim = object_animation({std::format("o2{}-{}", age, stem), "o2a-" + stem});
        const PropSource* rig = prop_source("jugglingRig");
        if (!rig_anim || !rig || rig->skeleton.bones.empty()) return;
        const auto pose = pose_skeleton(rig->skeleton, *rig_anim, tick, Animation::Skeletons::Object);
        for (int i = 0; i < 3; ++i) {
            const int slot = rig->skeleton.find(std::format("slot_jugglingrig_{}", i));
            if (slot < 0 || static_cast<size_t>(slot) >= pose.size()) continue;
            draw("jugglingBall", "jugglingBall", nullptr, 0, placed * sized * matrix(pose[static_cast<size_t>(slot)]));
        }
    }
}

const Animation* CreateASim::layered(const Animation& over, const Animation* under)
{
    // Many idles key only what moves (a look up keys the head and neck),
    // and the game plays them over the Sim's breathing; alone, everything
    // else would fall back to the bind pose: straight legs, arms out.
    if (!under || under == &over) return &over;
    const std::string key = over.name + "|" + under->name;
    if (auto it = m_layered.find(key); it != m_layered.end()) return it->second.get();
    auto merged = std::make_shared<Animation>(over);
    for (const AnimationChannel& c : under->channels) {
        const bool keyed = std::any_of(over.channels.begin(), over.channels.end(),
            [&](const AnimationChannel& o) { return o.name == c.name && o.attribute == c.attribute; });
        if (!keyed) merged->channels.push_back(c);
    }
    return m_layered.emplace(key, std::move(merged)).first->second.get();
}

// ---------------------------------------------------------------- family and editing

void CreateASim::edit_sim(int member)
{
    m_current = std::clamp(member, 0, static_cast<int>(m_household.size()) - 1);
    m_editing_sim = true;
    m_flyout = -1;
    m_sim_yaw = facing_yaw();
    m_zoom = m_zoom_goal = 0;
    show_step(0);
}

void CreateASim::finish_edit(bool keep)
{
    if (keep) {
        accept_sim();
    } else if (m_before_edit) {
        sim() = *m_before_edit;
        rebuild_sim();
    } else {
        // A new Sim cancelled: it goes.
        forget_member(static_cast<size_t>(m_current));
        m_household.erase(m_household.begin() + m_current);
        if (static_cast<size_t>(m_current) < m_visuals.size()) {
            if (m_visuals[static_cast<size_t>(m_current)].model >= 0) m_scene.remove(m_visuals[static_cast<size_t>(m_current)].model);
            drop_props(m_visuals[static_cast<size_t>(m_current)]);
            m_visuals.erase(m_visuals.begin() + m_current);
        }
        m_current = std::max(0, std::min(m_current, static_cast<int>(m_household.size()) - 1));
    }
    m_before_edit.reset();
    m_editing_sim = false;
    m_editing = nullptr;
    build_member_buttons();
    refresh_panels();
}

void CreateASim::build_member_buttons()
{
    m_members.clear();
    if (!m_loaded) return;
    // One button per Sim, then the add button, while the household has room
    // (the game allows eight).
    const size_t count = m_household.size() + (m_household.size() < 8 ? 1 : 0);
    for (size_t i = 0; i < count; ++i) {
        Member m;
        std::string error;
        if (!make_view(kHouseholdMemberLayout, m.view, error)) {
            log::warn("Create a Sim: household button unavailable: {}", error);
            return;
        }
        const bool add = i == m_household.size();
        show(m.view->find_caption("add sim"), add);
        show(m.view->find_caption("select button"), !add);
        show(m.view->find_caption("background"), !add);
        show(m.view->find_caption("sim shadow"), false);
        show(m.view->find_caption("add new"), add && m_flyout == static_cast<int>(i));
        show(m.view->find_caption("edit existing"), !add && m_flyout == static_cast<int>(i));
        if (!add) {
            const CasSim& s = m_household[i];
            const std::string name = s.first_name.empty() ? std::format("Sim {}", i + 1) : s.first_name;
            for (const char* tip : {"Edit %s", "Delete %s"}) {
                if (ui::Element* b = find_tip(m.view->root(), tip)) {
                    std::string t = tip;
                    t.replace(t.find("%s"), 2, name);
                    b->set("tiptext", t);
                }
            }
            m.view->set_latched(m.view->find_caption("select button"), static_cast<int>(i) == m_current);
        }
        m_members.push_back(std::move(m));
        if (!add) set_portrait(i);
    }
    place_member_buttons();
}

void CreateASim::set_portrait(size_t member)
{
    if (member >= m_members.size() || member >= m_visuals.size() || m_visuals[member].portrait.empty()) return;
    ui::View& view = *m_members[member].view;
    if (ui::Element* thumb = view.find_caption("sim thumb")) view.set_element_image(thumb, 64, 64, m_visuals[member].portrait);
}

void CreateASim::place_member_buttons()
{
    // Stacked up from the top of the puck, at the main layout's "sim
    // chooser anchor"'s left (the anchor itself sits level with the puck's
    // buttons, so stacking from it put the first button over them).
    float ax = 5, ay = 631;
    if (ui::Element* anchor = m_main.view->find_caption("sim chooser anchor")) absolute(*anchor, ax, ay);
    if (ui::Element* puck = m_main.view->find_caption("CAS PUC")) {
        float px = 0, py = 0;
        absolute(*puck, px, py);
        ay = std::min(ay, py - 2);
    }
    for (size_t i = 0; i < m_members.size(); ++i) {
        Member& m = m_members[i];
        m.x = m_main.x + ax;
        m.y = m_main.y + ay - 48.0f * static_cast<float>(i + 1);
        m.view->set_offset(m.x, m.y);
    }
}

void CreateASim::click_member(size_t index, const ui::Element& e)
{
    const std::string caption = caption_of(e);
    const std::string tip(e.get("tiptext").value_or(""));
    const bool add = index == m_household.size();
    if (caption == "add sim" || caption == "select button") {
        if (!add) m_current = static_cast<int>(index);
        m_flyout = m_flyout == static_cast<int>(index) ? -1 : static_cast<int>(index);
    } else if (tip == "Create A Sim") {
        m_flyout = -1;
        m_before_edit.reset();
        new_sim();
        return;
    } else if (tip == "Make A Child") {
        // Needs two adults of the household as parents: not yet.
        log::info("Create a Sim: Make A Child isn't available yet");
        m_flyout = -1;
    } else if (tip.starts_with("Edit ")) {
        m_before_edit = m_household[index];
        edit_sim(static_cast<int>(index));
        return;
    } else if (tip.starts_with("Delete ")) {
        forget_member(index);
        m_household.erase(m_household.begin() + static_cast<std::ptrdiff_t>(index));
        if (index < m_visuals.size()) {
            if (m_visuals[index].model >= 0) m_scene.remove(m_visuals[index].model);
            drop_props(m_visuals[index]);
            m_visuals.erase(m_visuals.begin() + static_cast<std::ptrdiff_t>(index));
        }
        m_current = std::max(0, std::min(m_current, static_cast<int>(m_household.size()) - 1));
        m_flyout = -1;
    }
    build_member_buttons();
}

// ---------------------------------------------------------------- family tree

namespace {
// Ages in order, youngest first, for who may be whose parent.
int age_rank(char age)
{
    switch (age) {
    case 'b': return 0;
    case 'p': return 1;
    case 'c': return 2;
    case 't': return 3;
    case 'a': return 4;
    case 'e': return 5;
    default: return 4;
    }
}

constexpr int kRoomie = -1;
constexpr float kFace = 36; // a portrait in the tree
} // namespace

void CreateASim::forget_member(size_t member)
{
    std::erase_if(m_relations, [&](const Relation& r) { return r.a == member || r.b == member; });
    for (Relation& r : m_relations) {
        if (r.a > member) --r.a;
        if (r.b > member) --r.b;
    }
}

int CreateASim::relation_choice(size_t from, size_t to) const
{
    // The choice as the relation dialog words it, for `from` dragged onto `to`.
    for (const Relation& r : m_relations) {
        const bool same = r.a == from && r.b == to, swapped = r.a == to && r.b == from;
        if (!same && !swapped) continue;
        if (r.kind == Relation::Kind::Parent) return same ? 2 : 3; // parent of / child of
        return r.kind == Relation::Kind::Spouse ? 1 : 0;
    }
    return kRoomie;
}

void CreateASim::set_relation(size_t a, size_t b, int choice)
{
    std::erase_if(m_relations, [&](const Relation& r) { return (r.a == a && r.b == b) || (r.a == b && r.b == a); });
    switch (choice) {
    case 0: m_relations.push_back({Relation::Kind::Sibling, a, b}); break;
    case 1:
        // One spouse each.
        std::erase_if(m_relations, [&](const Relation& r) {
            return r.kind == Relation::Kind::Spouse && (r.a == a || r.b == a || r.a == b || r.b == b);
        });
        m_relations.push_back({Relation::Kind::Spouse, a, b});
        break;
    case 2: m_relations.push_back({Relation::Kind::Parent, a, b}); break;
    case 3: m_relations.push_back({Relation::Kind::Parent, b, a}); break;
    default: break; // roommates: no relation
    }
}

void CreateASim::open_tree()
{
    m_relations_before = m_relations;
    m_tree_open = true;
    m_relation_open = false;
    m_drag = -1;
    m_flyout = -1;
    m_editing = nullptr;
    // The members' pictures, as on their buttons.
    m_tree_faces.clear();
    for (size_t i = 0; i < m_household.size(); ++i) {
        const bool has = i < m_visuals.size() && !m_visuals[i].portrait.empty();
        m_tree_faces.push_back(has ? m_renderer->create_texture(64, 64, m_visuals[i].portrait.data()) : nullptr);
    }
    lay_out_tree();
}

void CreateASim::close_tree(bool keep)
{
    if (!keep) m_relations = m_relations_before;
    m_tree_open = m_relation_open = false;
    m_drag = -1;
    m_tree_faces.clear();
    if (keep) {
        log::info("Create a Sim: family tree set, {} relationship(s)", m_relations.size());
    }
}

void CreateASim::lay_out_tree()
{
    // The dialog in the middle of the 1024x768 layout; the tree in its box,
    // parents above their children and spouses side by side.
    const ui::Element* root = m_tree.view->root();
    if (!root) return;
    m_tree.x = m_main.x + (kDesignW - root->area.w) / 2;
    m_tree.y = m_main.y + (kDesignH - root->area.h) / 2;
    m_tree.view->set_offset(m_tree.x, m_tree.y);

    const size_t n = m_household.size();
    std::vector<int> generation(n, 0);
    for (size_t pass = 0; pass < n; ++pass) {
        for (const Relation& r : m_relations) {
            if (r.kind == Relation::Kind::Parent) generation[r.b] = std::max(generation[r.b], generation[r.a] + 1);
        }
    }
    // Spouses share the deeper of their two rows.
    for (const Relation& r : m_relations) {
        if (r.kind != Relation::Kind::Spouse) continue;
        const int g = std::max(generation[r.a], generation[r.b]);
        generation[r.a] = generation[r.b] = g;
    }
    float bx = 17, by = 114, bw = 590, bh = 244;
    for (const auto& c : root->children) {
        if (c->clsid == "GZWinFlatRect" && c->area.w > 400) bx = c->area.x, by = c->area.y, bw = c->area.w, bh = c->area.h;
    }
    const int rows = 1 + *std::max_element(generation.begin(), generation.end());
    m_tree_nodes.clear();
    for (int g = 0; g < rows; ++g) {
        // The row's members, each spouse next to the other.
        std::vector<size_t> row;
        for (size_t i = 0; i < n; ++i) {
            if (generation[i] != g || std::find(row.begin(), row.end(), i) != row.end()) continue;
            row.push_back(i);
            for (const Relation& r : m_relations) {
                if (r.kind != Relation::Kind::Spouse || (r.a != i && r.b != i)) continue;
                const size_t other = r.a == i ? r.b : r.a;
                if (generation[other] == g && std::find(row.begin(), row.end(), other) == row.end()) row.push_back(other);
            }
        }
        const float gap = 14, width = static_cast<float>(row.size()) * kFace + static_cast<float>(row.size() - 1) * gap;
        const float step_y = std::min(80.0f, (bh - kFace) / static_cast<float>(std::max(1, rows - 1) + 1));
        const float y = m_tree.y + by + (bh - (static_cast<float>(rows - 1) * step_y + kFace)) / 2 + static_cast<float>(g) * step_y;
        for (size_t k = 0; k < row.size(); ++k) {
            m_tree_nodes.push_back({row[k], m_tree.x + bx + (bw - width) / 2 + static_cast<float>(k) * (kFace + gap), y});
        }
    }
}

void CreateASim::draw_tree()
{
    m_tree.view->draw_at(m_tree.x, m_tree.y);
    auto node_of = [&](size_t member) -> const TreeNode* {
        for (const TreeNode& t : m_tree_nodes) {
            if (t.member == member) return &t;
        }
        return nullptr;
    };
    // The game's lines: its dark blue, two wide.
    const gfx::Color line{5, 6, 113, 255};
    auto hline = [&](float x0, float x1, float y) { m_renderer->fill_rect({std::min(x0, x1) - 1, y - 1, std::abs(x1 - x0) + 2, 2}, line); };
    auto vline = [&](float x, float y0, float y1) { m_renderer->fill_rect({x - 1, std::min(y0, y1), 2, std::abs(y1 - y0)}, line); };
    constexpr float kDrop = 8; // from a picture's foot down to its couple's bar
    // A couple (spouses, or two parents of a child): a bar under them,
    // hanging from the middle of each picture's foot.
    auto bracket = [&](const TreeNode& a, const TreeNode& b) {
        const float foot = std::max(a.y, b.y) + kFace, bar = foot + kDrop;
        vline(a.x + kFace / 2, a.y + kFace, bar);
        vline(b.x + kFace / 2, b.y + kFace, bar);
        hline(a.x + kFace / 2, b.x + kFace / 2, bar);
        return std::pair{(a.x + b.x) / 2 + kFace / 2, bar};
    };
    for (const Relation& r : m_relations) {
        const TreeNode *a = node_of(r.a), *b = node_of(r.b);
        if (!a || !b) continue;
        if (r.kind == Relation::Kind::Spouse) bracket(*a, *b);
        if (r.kind == Relation::Kind::Sibling) {
            // Siblings without parents: a bar over them.
            const float top = std::min(a->y, b->y) - kDrop;
            vline(a->x + kFace / 2, top, a->y);
            vline(b->x + kFace / 2, top, b->y);
            hline(a->x + kFace / 2, b->x + kFace / 2, top);
        }
    }
    // Children: a line from their parents' bar (or a lone parent's foot)
    // down to the top of their picture, turning half way if they're off to
    // one side.
    for (size_t child = 0; child < m_household.size(); ++child) {
        std::vector<const TreeNode*> parents;
        for (const Relation& r : m_relations) {
            if (r.kind == Relation::Kind::Parent && r.b == child) {
                if (const TreeNode* p = node_of(r.a)) parents.push_back(p);
            }
        }
        const TreeNode* c = node_of(child);
        if (parents.empty() || !c) continue;
        std::sort(parents.begin(), parents.end(), [](const TreeNode* p, const TreeNode* q) { return p->x < q->x; });
        const auto [px, py] = parents.size() >= 2 ? bracket(*parents.front(), *parents.back())
                                                  : std::pair{parents.front()->x + kFace / 2, parents.front()->y + kFace};
        const float cx = c->x + kFace / 2;
        if (std::abs(cx - px) < 1) {
            vline(px, py, c->y);
            continue;
        }
        const float mid = std::max(py + kDrop, c->y - kDrop * 1.5f);
        vline(px, py, mid);
        hline(px, cx, mid);
        vline(cx, mid, c->y);
    }
    // The pictures, framed like the members' buttons: dark blue, a light
    // edge inside it, its corners rounded. The dragged one follows the mouse.
    for (size_t i = 0; i < m_tree_nodes.size(); ++i) {
        const TreeNode& t = m_tree_nodes[i];
        const bool dragged = static_cast<int>(i) == m_drag;
        const float x = dragged ? m_tree_drag_x - kFace / 2 : t.x, y = dragged ? m_tree_drag_y - kFace / 2 : t.y;
        auto rounded = [&](float l, float tp, float w, float h, gfx::Color col) {
            m_renderer->fill_rect({l + 2, tp, w - 4, h}, col);
            m_renderer->fill_rect({l, tp + 2, w, h - 4}, col);
            m_renderer->fill_rect({l + 1, tp + 1, w - 2, h - 2}, col);
        };
        rounded(x - 4, y - 4, kFace + 8, kFace + 8, line);
        rounded(x - 2, y - 2, kFace + 4, kFace + 4, {214, 222, 255, 255});
        m_renderer->fill_rect({x - 1, y - 1, kFace + 2, kFace + 2}, {66, 86, 170, 255});
        const gfx::Texture* face = t.member < m_tree_faces.size() ? m_tree_faces[t.member].get() : nullptr;
        m_renderer->fill_rect({x, y, kFace, kFace}, {112, 136, 214, 255});
        if (face) m_renderer->draw(*face, nullptr, {x, y, kFace, kFace});
    }
    if (m_relation_open) m_relation.view->draw_at(m_relation.x, m_relation.y);
}

void CreateASim::open_relation(size_t from, size_t to)
{
    // "Make <dragged> a" and the choices the two Sims' ages allow.
    ui::View& v = *m_relation.view;
    ui::Element* root = v.root();
    if (!root) return;
    auto name = [&](size_t i) { return m_household[i].first_name.empty() ? std::format("Sim {}", i + 1) : m_household[i].first_name; };
    const char from_age = m_household[from].look.age, to_age = m_household[to].look.age;
    const bool adults = (from_age == 'a' || from_age == 'e') && (to_age == 'a' || to_age == 'e');
    int parents_of_to = 0, parents_of_from = 0;
    for (const Relation& r : m_relations) {
        if (r.kind != Relation::Kind::Parent) continue;
        if (r.b == to && r.a != from) ++parents_of_to;
        if (r.b == from && r.a != to) ++parents_of_from;
    }
    const bool can_parent = (from_age == 'a' || from_age == 'e') && age_rank(from_age) > age_rank(to_age) && parents_of_to < 2;
    const bool can_child = (to_age == 'a' || to_age == 'e') && age_rank(to_age) > age_rank(from_age) && parents_of_from < 2;
    const std::pair<const char*, int> all[] = {{"Roomie of %s", kRoomie}, {"Sibling of %s", 0}, {"Spouse of %s", 1}, {"Child of %s", 3}, {"Parent of %s", 2}};
    m_rel_options.clear();
    float y = 54;
    for (const auto& [caption, choice] : all) {
        ui::Element* b = v.find_caption(caption);
        if (!b) continue;
        const bool allowed = choice == kRoomie || choice == 0 || (choice == 1 && adults) || (choice == 2 && can_parent) || (choice == 3 && can_child);
        show(b, allowed);
        if (!allowed) continue;
        b->area.y = y;
        y += 18;
        std::string text = caption;
        text.replace(text.find("%s"), 2, name(to));
        v.set_text(b, text);
        m_rel_options.push_back({choice, b});
    }
    // The buttons and the box grow with the list.
    const float extra = std::max(0.0f, y - 72);
    for (const char* tip : {"Accept", "Cancel"}) {
        if (ui::Element* b = find_tip(root, tip)) b->area.y = 81 + extra;
    }
    root->area.h = 128 + extra;
    if (ui::Element* make = v.find_caption("Make %s a")) v.set_text(make, std::format("Make {} a", name(from)));
    m_rel_from = from;
    m_rel_to = to;
    m_rel_choice = relation_choice(from, to);
    if (std::none_of(m_rel_options.begin(), m_rel_options.end(), [&](const auto& o) { return o.first == m_rel_choice; })) m_rel_choice = kRoomie;
    for (const auto& [choice, b] : m_rel_options) v.set_latched(b, choice == m_rel_choice);
    m_relation.x = m_tree.x + (m_tree.view->root()->area.w - root->area.w) / 2;
    m_relation.y = m_tree.y + (m_tree.view->root()->area.h - root->area.h) / 2;
    v.set_offset(m_relation.x, m_relation.y);
    m_relation_open = true;
}

void CreateASim::close_relation(bool keep)
{
    if (keep) set_relation(m_rel_from, m_rel_to, m_rel_choice);
    m_relation_open = false;
    lay_out_tree();
}

bool CreateASim::tree_mouse_down(float x, float y)
{
    if (!m_tree_open) return false;
    m_tree_pressed = nullptr;
    if (m_relation_open) {
        m_relation.view->on_mouse_down(x, y);
        m_tree_pressed = &m_relation;
        return true;
    }
    for (size_t i = 0; i < m_tree_nodes.size(); ++i) {
        const TreeNode& t = m_tree_nodes[i];
        if (x >= t.x && y >= t.y && x < t.x + kFace && y < t.y + kFace) {
            m_drag = static_cast<int>(i);
            m_tree_drag_x = x;
            m_tree_drag_y = y;
            return true;
        }
    }
    m_tree.view->on_mouse_down(x, y);
    m_tree_pressed = &m_tree;
    return true;
}

bool CreateASim::tree_mouse_move(float x, float y)
{
    if (!m_tree_open) return false;
    if (m_drag >= 0) {
        m_tree_drag_x = x;
        m_tree_drag_y = y;
    }
    (m_relation_open ? m_relation : m_tree).view->on_mouse_move(x, y);
    return true;
}

bool CreateASim::tree_mouse_up(float x, float y)
{
    if (!m_tree_open) return false;
    if (m_drag >= 0) {
        // Dropped on another Sim: ask how they're related.
        const size_t from = m_tree_nodes[static_cast<size_t>(m_drag)].member;
        m_drag = -1;
        for (const TreeNode& t : m_tree_nodes) {
            if (t.member != from && x >= t.x - 6 && y >= t.y - 6 && x < t.x + kFace + 6 && y < t.y + kFace + 6) {
                if (m_sound) m_sound(ui::View::kDefaultClickSound);
                open_relation(from, t.member);
                break;
            }
        }
        return true;
    }
    Panel* pressed = m_tree_pressed;
    m_tree_pressed = nullptr;
    if (!pressed || !pressed->view->on_mouse_up(x, y)) return true;
    const ui::Element* e = pressed->view->clicked();
    if (!e) return true;
    const std::string tip(e->get("tiptext").value_or(""));
    if (pressed == &m_relation) {
        for (const auto& [choice, b] : m_rel_options) {
            if (b == e) {
                m_rel_choice = choice;
                for (const auto& [c, other] : m_rel_options) m_relation.view->set_latched(other, c == choice);
            }
        }
        if (tip == "Accept") close_relation(true);
        if (tip == "Cancel") close_relation(false);
    } else {
        if (tip == "Accept") close_tree(true);
        if (tip == "Cancel") close_tree(false);
    }
    return true;
}

CreatedFamily CreateASim::created_family() const
{
    CreatedFamily f;
    f.name = m_family_name;
    for (size_t i = 0; i < m_household.size(); ++i) {
        const CasSim& s = m_household[i];
        CreatedFamily::Member m;
        m.first_name = s.first_name.empty() ? std::format("Sim {}", i + 1) : s.first_name;
        m.age = s.look.age;
        m.gender = s.look.gender;
        m.aspiration = s.aspiration;
        m.zodiac = s.zodiac;
        m.personality = s.personality;
        if (i < m_visuals.size()) {
            m.portrait = m_visuals[i].portrait;
            if (m_visuals[i].model >= 0) {
                m.body = std::make_shared<const Model>(m_visuals[i].mesh);
                m.rig = std::make_shared<const SimRig>(m_visuals[i].rig);
            }
        }
        f.members.push_back(std::move(m));
    }
    for (const Relation& r : m_relations) f.relations.push_back({static_cast<CreatedFamily::Relation::Kind>(r.kind), r.a, r.b});
    return f;
}

// ---------------------------------------------------------------- panels

void CreateASim::show_step(int step)
{
    m_step = std::clamp(step, 0, 5);
    m_editing = nullptr;
    // As in the game, heads, hair and makeup (steps 2 to 4) are done close up
    // on the face; the other steps show the whole Sim.
    m_zoom_goal = m_step >= 1 && m_step <= 3 ? 1.0f : 0.0f;
    refresh_panels();
}

void CreateASim::refresh_panels()
{
    // Editing a Sim shows the steps; the family view shows the household
    // bar, the family buttons and the members.
    show(m_main.view->find_caption("CreateSim Controls"), m_editing_sim);
    show(m_main.view->find_caption("Household"), !m_editing_sim);
    // The family's own buttons on the puck stay, greyed out, while a Sim is
    // being made: accept and cancel, the household details, the family tree
    // and the options.
    for (uint32_t id : {0x122u, 0x105u, 0xccb70000u, 0xccb70001u, 0xccb70002u}) {
        if (ui::Element* b = m_main.view->find(id)) {
            show(b, true);
            b->set("winflag_enabled", m_editing_sim ? "no" : "yes");
        }
    }
    // The family name as typed (the field's own words until then; nothing
    // while it's being typed into).
    if (ui::Element* family = m_main.view->find_caption("Enter Family Name")) {
        if (!m_family_name.empty() || m_editing == family) m_main.view->set_text(family, m_family_name);
        else m_main.view->set_text(family, caption_of(*family));
    }
    if (m_household.empty()) return;
    const CasSim& s = sim();
    // The step buttons: the open step's stays down.
    if (ui::Element* wizard = m_main.view->find_caption("full wizard")) {
        int i = 0;
        for (auto& b : wizard->children) {
            if (b->clsid != "GZWinBtn" || caption_of(*b) == "DONE!") continue;
            m_main.view->set_latched(b.get(), i == m_step);
            ++i;
        }
    }
    // Under the Sim, while it's edited: its whole name, as the game shows it.
    if (ui::Element* name = m_main.view->find_caption("Enter First Name")) {
        std::string whole = s.first_name;
        if (!m_family_name.empty()) whole += (whole.empty() ? "" : " ") + m_family_name;
        m_main.view->set_text(name, whole);
    }

    // Step 1: name, gender, age, skin tone, fitness.
    ui::View& one = *m_steps[0].view;
    if (ui::Element* first = one.find_caption("Enter First Name")) one.set_text(first, s.first_name);
    one.set_latched(find_tip(one.root(), "Female"), s.look.gender == 'f');
    one.set_latched(find_tip(one.root(), "Male"), s.look.gender == 'm');
    const std::pair<const char*, char> ages[] = {{"Toddler", 'p'}, {"Child", 'c'}, {"Teenager", 't'}, {"Adult", 'a'}, {"Elder", 'e'}};
    for (const auto& [tip, age] : ages) one.set_latched(find_tip(one.root(), tip), s.look.age == age);
    std::function<void(ui::Element&)> tones = [&](ui::Element& e) {
        if (e.clsid == "GZWinBtn" && tone_caption(e) > 0) one.set_latched(&e, tone_caption(e) == s.look.skin_tone);
        for (auto& c : e.children) tones(*c);
    };
    if (one.root()) tones(*one.root());

    // Step 3: hair colors.
    ui::View& three = *m_steps[2].view;
    std::function<void(ui::Element&)> hair = [&](ui::Element& e) {
        if (e.clsid == "GZWinBtn" && tone_caption(e) > 0) three.set_latched(&e, tone_caption(e) == s.hair_tone);
        for (auto& c : e.children) hair(*c);
    };
    if (three.root()) hair(*three.root());

    // Step 5: the open category and slot.
    ui::View& five = *m_steps[4].view;
    for (const ClothesCategory& c : kClothes) {
        five.set_latched(find_tip(five.root(), c.button), c.category == m_clothes_category);
        show(five.find_caption(c.title), c.category == m_clothes_category);
    }
    five.set_latched(find_tip(five.root(), "Tops"), m_clothes_slot == cas::kTop);
    five.set_latched(find_tip(five.root(), "Bottoms"), m_clothes_slot == cas::kBottom);
    five.set_latched(find_tip(five.root(), "Outfits"), m_clothes_slot == cas::kBody);

    // Step 6: aspirations for the Sim's age, the zodiac sign.
    ui::View& six = *m_steps[5].view;
    const bool young = s.look.age == 'p' || s.look.age == 'c';
    show(six.find_caption("Tod/Child Aspirations"), young);
    show(six.find_caption("TAE Aspirations"), !young);
    for (const auto& [caption, flag] : kAspirations) {
        if (ui::Element* b = six.find_caption(caption)) six.set_latched(b, s.aspiration == flag);
    }
    for (int i = 0; i < 12; ++i) {
        show(six.find_caption(std::format("{} bg", kZodiacNames[i])), i == s.zodiac);
        if (ui::Element* b = six.find_caption(kZodiacNames[i])) six.set_latched(b, i == s.zodiac);
    }
    if (ui::Element* z = six.find_caption("(zodiac)")) {
        std::string name = kZodiacNames[s.zodiac];
        if (name == "sagitarius") name = "sagittarius";
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        six.set_text(z, name);
    }

    fill_hair_grid();
    fill_clothing_grid();
    fill_head_grid();
    fill_overlay_grid();
    fill_face_tab();
}

void CreateASim::place(Panel& panel, float logical_w, float logical_h)
{
    (void)logical_w;
    // A step panel hangs from the main layout's anchor its marker names.
    uint32_t anchor_id = 0;
    ui::Element* marker = panel.view->root() ? anchor_marker(*panel.view->root(), anchor_id) : nullptr;
    ui::Element* anchor = anchor_id ? m_main.view->find(anchor_id) : nullptr;
    if (!marker || !anchor) return;
    float ax = 0, ay = 0, mx = 0, my = 0;
    absolute(*anchor, ax, ay);
    absolute(*marker, mx, my);
    // The panel's root is drawn at its own top left.
    const ui::Element* root = panel.view->root();
    panel.x = m_main.x + ax - (mx - root->area.x);
    panel.y = m_main.y + ay - (my - root->area.y);
    (void)logical_h;
    panel.view->set_offset(panel.x, panel.y);
}

void CreateASim::lay_out(float logical_w, float logical_h)
{
    // The layouts are drawn at the left, bottom aligned, as the game draws
    // them at 1024x768; a wider window shows more of the studio at the right.
    m_main.x = 0;
    m_main.y = logical_h - kDesignH;
    (void)logical_w;
    m_main.view->set_offset(m_main.x, m_main.y);
    for (Panel& p : m_steps) place(p, logical_w, logical_h);
}

// ---------------------------------------------------------------- grids

void CreateASim::fill_hair_grid()
{
    if (!m_loaded || m_household.empty()) return;
    const CasSim& s = sim();
    auto items = m_catalog.hair_styles(s.look.age, s.look.gender, s.hair_tone);
    for (auto& p : items) p = m_catalog.recolor(*p, s.hair_tone);
    if (items != m_hair_grid.items) {
        m_hair_grid.items = std::move(items);
        m_hair_grid.page = std::min(m_hair_grid.page, m_hair_grid.pages() - 1);
    }
}

void CreateASim::fill_clothing_grid()
{
    if (!m_loaded || m_household.empty()) return;
    const CasSim& s = sim();
    auto items = m_catalog.parts(m_clothes_slot, s.look.age, s.look.gender, m_clothes_category);
    if (items != m_clothes_grid.items) {
        m_clothes_grid.items = std::move(items);
        m_clothes_grid.page = 0;
    }
}

void CreateASim::load_face_archetypes()
{
    // The face archetypes are property sets of their own type: one per face,
    // with the ages and genders it's for.
    constexpr uint32_t kFaceArchetype = 0x8C93E35C;
    m_face_archetypes.clear();
    for (const ResourceKey& key : m_resources.keys_of_type(kFaceArchetype)) {
        std::string error;
        auto data = m_resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        const std::string* name = props->get("name");
        if (!type || *type != "facearchetype" || !name || name->empty()) continue;
        m_face_archetypes.push_back({*name, props->get_u32("age").value_or(0), props->get_u32("gender").value_or(0)});
    }
    std::sort(m_face_archetypes.begin(), m_face_archetypes.end(), [](const FaceArchetype& a, const FaceArchetype& b) { return a.name < b.name; });
    log::info("Create a Sim: {} face archetypes", m_face_archetypes.size());
}

void CreateASim::fill_head_grid()
{
    if (!m_loaded || m_household.empty()) return;
    const CasSim& s = sim();
    const uint32_t age = age_flag(s.look.age), gender = s.look.gender == 'f' ? cas::kFemale : cas::kMale;
    // The plain face first, then the archetypes made for this age and gender.
    std::vector<std::string> faces{""};
    for (const FaceArchetype& a : m_face_archetypes) {
        if ((a.ages & age) && (a.genders & gender) && a.name.find("base_base") == std::string::npos && face_usable(a.name)) {
            faces.push_back(a.name);
        }
    }
    if (faces != m_head_grid.faces) {
        log::debug("Create a Sim: {} faces in the head bin", faces.size());
        m_head_grid.faces = std::move(faces);
        m_head_grid.page = std::min(m_head_grid.page, m_head_grid.pages() - 1);
    }
    // The pictures show this Sim's head: drawn again when it changes.
    std::string who = std::format("{}{}{}", s.look.age, s.look.gender, s.look.skin_tone);
    for (const auto& p : s.look.parts) {
        if (p.category == "hair" || p.category == "face") who += std::format(" {}", p.key);
    }
    if (who != m_face_thumbs_for) {
        m_face_thumbs_for = who;
        m_face_thumbs.clear();
        m_face_thumb_queue.clear();
        ++m_face_generation;
        if (m_thumb_worker) m_thumb_worker->drop_faces(m_face_generation);
    }
}

void CreateASim::load_overlays()
{
    m_overlays.clear();
    auto tone_of = [](const PropertySet& props) {
        // The hair tone is written as a GUID whose first part is the tone.
        const std::string* tone = props.get("hairtone");
        return tone ? static_cast<int>(std::strtoul(tone->c_str(), nullptr, 16)) : 0;
    };
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::MeshOverlay)) {
        std::string error;
        auto data = m_resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        const std::string* name = props->get("name");
        if (!type || *type != "meshoverlay" || !name) continue;
        const uint32_t subtype = props->get_u32("subtype").value_or(0);
        Overlay o{*name, key, props->get_u32("age").value_or(0), props->get_u32("gender").value_or(0), subtype, tone_of(*props),
            subtype == 0 ? "facialhair" : "glasses"};
        m_overlays.push_back(std::move(o));
    }
    const size_t meshes = m_overlays.size();
    for (const ResourceKey& key : m_resources.keys_of_type(type_ids::TextureOverlay)) {
        std::string error;
        auto data = m_resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        const std::string* name = props->get("name");
        if (!type || *type != "textureoverlay" || !name) continue;
        // Flag 1: the game's own, not offered (zits, hickeys, the alien's eyes).
        if (props->get_u32("flags").value_or(0) & 1) continue;
        // By subtype, and bin where one subtype fills two (eyeliner, eyeshadow).
        const uint32_t subtype = props->get_u32("subtype").value_or(0), bin = props->get_u32("bin").value_or(0);
        std::string category;
        switch (subtype) {
        case 0: category = bin == 1 ? "stubble" : "facialhair"; break;
        case 1: category = "brows"; break;
        case 2: category = "lipstick"; break;
        case 4: category = "costume"; break;
        case 6: category = "blush"; break;
        case 7: category = bin == 6 ? "eyeliner" : "eyeshadow"; break;
        default: continue; // eye colours (genetics, not makeup), the burglar's mask
        }
        m_overlays.push_back({*name, key, props->get_u32("age").value_or(0), props->get_u32("gender").value_or(0), subtype, tone_of(*props),
            std::move(category)});
    }
    std::sort(m_overlays.begin(), m_overlays.end(), [](const Overlay& a, const Overlay& b) { return a.name < b.name; });
    log::info("Create a Sim: {} mesh overlays (glasses, facial hair), {} painted (eyebrows, makeup, stubble)", meshes,
        m_overlays.size() - meshes);
    // Each category's none, last (by name, sorted ahead of nothing).
    for (const char* category : {"glasses", "facialhair", "stubble", "brows", "lipstick", "costume", "blush", "eyeliner", "eyeshadow"}) {
        Overlay none;
        none.category = category;
        none.ages = none.genders = ~0u;
        m_overlays.push_back(std::move(none));
    }
}

int CreateASim::no_overlay(const std::string& category) const
{
    for (size_t i = 0; i < m_overlays.size(); ++i) {
        if (m_overlays[i].key.type == 0 && m_overlays[i].category == category) return static_cast<int>(i);
    }
    return -1;
}

bool CreateASim::overlay_fits(const Overlay& o, const CasSim& s) const
{
    const uint32_t gender = s.look.gender == 'f' ? cas::kFemale : cas::kMale;
    if (!(o.ages & age_flag(s.look.age)) || !(o.genders & gender)) return false;
    // Hair-coloured ones (eyebrows, beards, stubble) in the hair's tone.
    const int tone = s.hair_tone == cas::kGrey ? 5 : s.hair_tone;
    return o.hair_tone == 0 || o.hair_tone == tone;
}

void CreateASim::fit_overlays(CasSim& s) const
{
    auto overlay_of = [&](const SimLook::Part& p) -> const Overlay* {
        for (const Overlay& o : m_overlays) {
            if (o.key.type != 0 && o.key == p.key) return &o;
        }
        return nullptr;
    };
    // The same style (the name less its tone: "uuface_browcombed") that fits.
    auto refit = [&](const Overlay& o) -> const Overlay* {
        const std::string stem = o.name.substr(0, o.name.rfind('_'));
        for (const Overlay& c : m_overlays) {
            if (c.key.type != 0 && c.category == o.category && c.name.substr(0, c.name.rfind('_')) == stem && overlay_fits(c, s)) return &c;
        }
        return nullptr;
    };
    bool brows = false;
    for (auto it = s.look.parts.begin(); it != s.look.parts.end();) {
        const Overlay* o = overlay_of(*it);
        if (!o || overlay_fits(*o, s)) {
            brows = brows || (o && o->category == "brows");
            ++it;
            continue;
        }
        if (const Overlay* fit = refit(*o)) {
            it->key = fit->key;
            brows = brows || fit->category == "brows";
            ++it;
        } else {
            it = s.look.parts.erase(it);
        }
    }
    // Every Sim has eyebrows: combed ones, unless none of those fit.
    if (!brows) {
        const Overlay* pick = nullptr;
        for (const Overlay& o : m_overlays) {
            if (o.key.type == 0 || o.category != "brows" || !overlay_fits(o, s)) continue;
            if (!pick || (o.name.starts_with("uuface_browcombed") && !pick->name.starts_with("uuface_browcombed"))) pick = &o;
        }
        if (pick) s.look.parts.push_back({pick->category, pick->key});
    }
}

void CreateASim::fill_overlay_grid()
{
    if (!m_loaded || m_household.empty()) return;
    const CasSim& s = sim();
    ui::View& four = *m_steps[3].view;
    // The tab's panel: makeup has its own; the rest share the big grid, under
    // their own title.
    const bool makeup = m_cosmetics_tab == 2;
    show(four.find(0x6c6e1002), makeup);
    show(four.find(0x6c6e1000), !makeup);
    if (ui::Element* component = four.find(0x6ca52066)) {
        show(component, !makeup);
        for (auto& c : component->children) {
            if ((c->id & 0xFFFFFFF0u) == 0x0de60000) show(c.get(), static_cast<int>(c->id - 0x0de60000) == m_cosmetics_tab);
        }
    }
    for (uint32_t t = 0; t < 6; ++t) {
        if (ui::Element* b = four.find(0x6c6e0000 + t)) four.set_latched(b, static_cast<int>(t) == m_cosmetics_tab);
    }
    // A category's choices that fit the Sim, none first (eyebrows can't
    // come off).
    auto choices = [&](const std::string& category) {
        std::vector<int> out;
        if (category != "brows") out.push_back(no_overlay(category));
        for (size_t i = 0; i < m_overlays.size(); ++i) {
            const Overlay& o = m_overlays[i];
            if (o.key.type != 0 && o.category == category && overlay_fits(o, s)) out.push_back(static_cast<int>(i));
        }
        if (out.size() == 1 && out[0] == no_overlay(category)) out.clear();
        return out;
    };
    auto set = [](Grid& grid, std::vector<int> overlays) {
        if (overlays == grid.overlays) return;
        grid.overlays = std::move(overlays);
        grid.page = std::min(grid.page, grid.pages() - 1);
    };
    constexpr const char* kTabCategories[6] = {"brows", "glasses", "", "costume", "stubble", "facialhair"};
    const int tab = std::clamp(m_cosmetics_tab, 0, 5);
    set(m_overlay_grid, makeup ? std::vector<int>{} : choices(kTabCategories[tab]));
    constexpr const char* kRows[4] = {"eyeshadow", "eyeliner", "blush", "lipstick"};
    for (size_t r = 0; r < m_makeup_grids.size(); ++r) set(m_makeup_grids[r], makeup ? choices(kRows[r]) : std::vector<int>{});
}

void CreateASim::wear_overlay(int overlay)
{
    if (overlay < 0 || static_cast<size_t>(overlay) >= m_overlays.size()) return;
    CasSim& s = sim();
    const Overlay& o = m_overlays[static_cast<size_t>(overlay)];
    std::erase_if(s.look.parts, [&](const SimLook::Part& p) { return p.category == o.category; });
    if (o.key.type != 0) s.look.parts.push_back({o.category, o.key});
    rebuild_sim();
}

namespace {

// Step 3's tabs (hair, the whole face, brow, eyes, nose, mouth, jaw) and the
// panels they open.
constexpr std::array<uint32_t, 7> kFaceTabs{0x4cb80000, 0x4cb80006, 0x4cb80001, 0x4cb80002, 0x4cb80003, 0x4cb80004, 0x4cb80005};
constexpr std::array<uint32_t, 7> kFacePanels{0x6cb8a784, 0xed2a53c1, 0x8cb8a7a5, 0xacb8a7bb, 0x2cb8a844, 0x4cb8a856, 0x4cb8a868};
constexpr uint32_t kArchetypeComponent = 0xacb8a9ae;
constexpr uint32_t kModifierComponent = 0x4ca50588;

// A layout constant ("kCAFModifiersGridNumRows=3") among an element's texts.
std::optional<int> layout_constant(const ui::Element* e, std::string_view key)
{
    if (!e) return std::nullopt;
    std::function<std::optional<int>(const ui::Element&)> walk = [&](const ui::Element& x) -> std::optional<int> {
        const std::string c = caption_of(x);
        if (c.size() > key.size() && c.compare(0, key.size(), key) == 0 && c[key.size()] == '=') return std::atoi(c.c_str() + key.size() + 1);
        for (const auto& child : x.children) {
            if (auto v = walk(*child)) return v;
        }
        return std::nullopt;
    };
    return walk(*e);
}

} // namespace

void CreateASim::fill_face_tab()
{
    if (!m_loaded || m_household.empty()) return;
    ui::View& three = *m_steps[2].view;
    for (size_t t = 0; t < kFaceTabs.size(); ++t) {
        show(three.find(kFacePanels[t]), static_cast<int>(t) == m_face_tab);
        if (ui::Element* b = three.find(kFaceTabs[t])) three.set_latched(b, static_cast<int>(t) == m_face_tab);
    }
    m_arch_grid.area = m_mod_grid.area = nullptr;
    if (m_face_tab == 0) return;
    ui::Element* panel = three.find(kFacePanels[static_cast<size_t>(m_face_tab)]);
    ui::Element* archetypes = panel ? panel->find(kArchetypeComponent) : nullptr;
    ui::Element* modifiers = panel ? panel->find(kModifierComponent) : nullptr;
    show(archetypes, true);
    show(modifiers, true);
    // The eyes' colour bin is painted on (not yet).
    if (m_face_tab == 3) show(panel->find(0xacb8a9af), false);
    if (archetypes) {
        m_arch_grid.area = archetypes->find(0x4011);
        m_arch_grid.columns = layout_constant(archetypes, "kCAFArchetypesGridNumColumns").value_or(3);
        m_arch_grid.rows = layout_constant(archetypes, "kCAFArchetypesGridNumRows").value_or(2);
    }
    if (modifiers) {
        m_mod_grid.area = modifiers->find(0x4011);
        m_mod_grid.columns = layout_constant(modifiers, "kCAFModifiersGridNumColumns").value_or(2);
        m_mod_grid.rows = layout_constant(modifiers, "kCAFModifiersGridNumRows").value_or(3);
    }
    // The archetypes are the head bin's faces; each region can take one.
    std::vector<std::string> faces = m_head_grid.faces;
    if (faces != m_arch_grid.faces) {
        m_arch_grid.faces = std::move(faces);
        m_arch_grid.page = std::min(m_arch_grid.page, m_arch_grid.pages() - 1);
    }
    // The tab's sliders: the face modifiers of its group.
    if (m_face_modifiers.empty()) load_face_modifiers();
    std::vector<int> mods;
    const uint32_t group = static_cast<uint32_t>(m_face_tab - 1);
    for (size_t i = 0; i < m_face_modifiers.size(); ++i) {
        if (m_face_modifiers[i].group == group && (m_face_modifiers[i].ages & age_flag(sim().look.age))) mods.push_back(static_cast<int>(i));
    }
    if (mods != m_mod_grid.modifiers) {
        m_mod_grid.modifiers = std::move(mods);
        m_mod_grid.page = std::min(m_mod_grid.page, m_mod_grid.pages() - 1);
    }
}

const gfx::Texture* CreateASim::modifier_icon(uint32_t id)
{
    auto it = m_modifier_icons.find(id);
    if (it != m_modifier_icons.end()) return it->second.get();
    std::unique_ptr<gfx::Texture>& t = m_modifier_icons[id];
    // The slider ends' pictures are ui.package images.
    std::string error;
    if (auto data = m_resources.read(ResourceKey{0x856DDBAC, 0x499DB772, id, 0}, error)) {
        if (auto img = decode_image(*data, error)) t = m_renderer->create_texture(img->width, img->height, img->rgba.data());
    }
    return t.get();
}

namespace {

// Where a slider cell's parts are: its two pictures side by side, the bar under them.
struct SliderCell {
    gfx::FRect left, right, bar;
};
SliderCell slider_cell(float x, float y, float w, float h)
{
    const float pic = std::min((w - 12) / 2, h - 22);
    const float px = x + (w - 2 * pic - 4) / 2;
    return {{px, y + 2, pic, pic}, {px + pic + 4, y + 2, pic, pic}, {px + 4, y + pic + 8, 2 * pic - 4, 10}};
}

} // namespace

void CreateASim::draw_modifiers(Grid& grid)
{
    if (!grid.area) return;
    float gx = 0, gy = 0;
    absolute(*grid.area, gx, gy);
    const ui::Element* root = grid.panel->view->root();
    gx += grid.panel->x - root->area.x;
    gy += grid.panel->y - root->area.y;
    const float cw = grid.area->area.w / static_cast<float>(grid.columns), ch = grid.area->area.h / static_cast<float>(grid.rows);
    const CasSim& s = sim();
    for (int i = 0; i < grid.count_per_page(); ++i) {
        const int index = grid.page * grid.count_per_page() + i;
        if (index >= grid.size()) break;
        const FaceModifier& m = m_face_modifiers[static_cast<size_t>(grid.modifiers[static_cast<size_t>(index)])];
        const float x = gx + static_cast<float>(i % grid.columns) * cw + 3, y = gy + static_cast<float>(i / grid.columns) * ch + 3;
        const SliderCell c = slider_cell(x, y, cw - 6, ch - 6);
        m_renderer->fill_rect({x, y, cw - 6, ch - 6}, index == grid.hovered ? gfx::Color{255, 255, 200, 40} : gfx::Color{20, 40, 90, 60});
        for (int k = 0; k < 2; ++k) {
            const gfx::FRect& r = k == 0 ? c.left : c.right;
            // Button pictures: four states side by side (off, plain, picked,
            // under the pointer).
            if (const gfx::Texture* t = modifier_icon(m.images[k])) {
                const bool states = t->width() >= 2 * t->height();
                const float fw = states ? static_cast<float>(t->width()) / 4 : static_cast<float>(t->width());
                const float state = states ? (index == grid.hovered && m_mouse_x >= r.x && m_mouse_x < r.x + r.w && m_mouse_y >= r.y && m_mouse_y < r.y + r.h ? 3.0f : 1.0f) : 0.0f;
                const gfx::FRect src{fw * state, 0, fw, static_cast<float>(t->height())};
                m_renderer->draw(*t, &src, r);
            }
        }
        // The bar, its middle marked, and the knob where the slider is.
        auto it = s.sculpt.find(m.name);
        const float value = it == s.sculpt.end() ? 0.0f : it->second;
        m_renderer->fill_rect({c.bar.x, c.bar.y + 3, c.bar.w, 4}, {230, 235, 255, 200});
        m_renderer->fill_rect({c.bar.x + c.bar.w / 2 - 1, c.bar.y + 1, 2, 8}, {60, 70, 140, 220});
        const float kx = c.bar.x + (value + 1) / 2 * c.bar.w;
        m_renderer->fill_rect({kx - 4, c.bar.y - 1, 8, 12}, {40, 50, 120, 255});
        m_renderer->fill_rect({kx - 3, c.bar.y, 6, 10}, value == 0 ? gfx::Color{200, 210, 255, 255} : gfx::Color{120, 255, 120, 255});
    }
}

void CreateASim::slide(float x, float y, bool start)
{
    Grid& grid = m_mod_grid;
    if (start) {
        m_sliding = -1;
        const int cell = m_step == 2 && m_face_tab > 0 ? grid_cell_at(grid, x, y) : -1;
        if (cell < 0 || cell >= grid.size()) return;
        m_sliding = grid.modifiers[static_cast<size_t>(cell)];
    }
    if (m_sliding < 0) return;
    // The held slider's cell, wherever the pointer has gone since.
    int at = -1;
    for (int i = 0; i < grid.count_per_page(); ++i) {
        const int index = grid.page * grid.count_per_page() + i;
        if (index < grid.size() && grid.modifiers[static_cast<size_t>(index)] == m_sliding) at = i;
    }
    if (at < 0 || !grid.area) return;
    float gx = 0, gy = 0;
    absolute(*grid.area, gx, gy);
    const ui::Element* root = grid.panel->view->root();
    gx += grid.panel->x - root->area.x;
    gy += grid.panel->y - root->area.y;
    const float cw = grid.area->area.w / static_cast<float>(grid.columns), ch = grid.area->area.h / static_cast<float>(grid.rows);
    const SliderCell c = slider_cell(gx + static_cast<float>(at % grid.columns) * cw + 3, gy + static_cast<float>(at / grid.columns) * ch + 3, cw - 6, ch - 6);
    const int which = m_sliding;
    const std::string& name = m_face_modifiers[static_cast<size_t>(which)].name;
    float value;
    if (start && y < c.bar.y - 4) {
        // A picture: a step toward that end.
        auto it = sim().sculpt.find(name);
        const float now = it == sim().sculpt.end() ? 0.0f : it->second;
        value = x < c.right.x ? now - 0.25f : now + 0.25f;
        m_sliding = -1;
    } else {
        value = (x - c.bar.x) / c.bar.w * 2 - 1;
    }
    value = std::clamp(value, -1.0f, 1.0f);
    if (std::abs(value) < 0.06f) value = 0; // the middle holds
    float& slot = sim().sculpt[name];
    if (slot != value) {
        slot = value;
        m_reshape_due = true;
    }
}

void CreateASim::set_face(const std::string& face)
{
    CasSim& s = sim();
    if (s.face == face) return;
    s.face = face;
    rebuild_sim();
}

const gfx::Texture* CreateASim::face_thumbnail(const std::string& face)
{
    auto it = m_face_thumbs.find(face);
    if (it == m_face_thumbs.end()) {
        m_face_thumbs[face];
        m_face_thumb_queue.push_back(face);
        return nullptr;
    }
    return it->second.texture.get();
}

int CreateASim::grid_cell_at(const Grid& grid, float x, float y) const
{
    if (!grid.area || !grid.panel || !grid.panel->view->visible()) return -1;
    float gx = 0, gy = 0;
    absolute(*grid.area, gx, gy);
    const ui::Element* root = grid.panel->view->root();
    gx += grid.panel->x - root->area.x;
    gy += grid.panel->y - root->area.y;
    const float cw = grid.area->area.w / static_cast<float>(grid.columns), ch = grid.area->area.h / static_cast<float>(grid.rows);
    if (x < gx || y < gy || x >= gx + grid.area->area.w || y >= gy + grid.area->area.h) return -1;
    const int col = static_cast<int>((x - gx) / cw), row = static_cast<int>((y - gy) / ch);
    const int index = grid.page * grid.count_per_page() + row * grid.columns + col;
    return index < grid.size() ? index : -1;
}

void CreateASim::draw_grid(Grid& grid)
{
    if (!grid.area) return;
    float gx = 0, gy = 0;
    absolute(*grid.area, gx, gy);
    const ui::Element* root = grid.panel->view->root();
    gx += grid.panel->x - root->area.x;
    gy += grid.panel->y - root->area.y;
    const float cw = grid.area->area.w / static_cast<float>(grid.columns), ch = grid.area->area.h / static_cast<float>(grid.rows);
    const CasSim& s = sim();
    for (int i = 0; i < grid.count_per_page(); ++i) {
        const int index = grid.page * grid.count_per_page() + i;
        if (index >= grid.size()) break;
        const float x = gx + static_cast<float>(i % grid.columns) * cw + 3, y = gy + static_cast<float>(i / grid.columns) * ch + 3;
        if (!grid.overlays.empty()) {
            const int o = grid.overlays[static_cast<size_t>(index)];
            const Overlay& ov = m_overlays[static_cast<size_t>(o)];
            const bool worn = ov.key.type == 0 ? std::none_of(s.look.parts.begin(), s.look.parts.end(),
                                                     [&](const SimLook::Part& p) { return p.category == ov.category; })
                                               : std::any_of(s.look.parts.begin(), s.look.parts.end(),
                                                     [&](const SimLook::Part& p) { return p.key == ov.key; });
            m_renderer->fill_rect({x, y, cw - 6, ch - 6}, worn ? gfx::Color{255, 255, 255, 120} : gfx::Color{20, 40, 90, 90});
            if (const gfx::Texture* t = face_thumbnail(std::format("xmol:{}", o))) draw_fitted(*t, {x, y, cw - 6, ch - 6});
            if (index == grid.hovered) m_renderer->fill_rect({x, y, cw - 6, ch - 6}, {255, 255, 200, 50});
            continue;
        }
        if (!grid.faces.empty()) {
            const std::string& face = grid.faces[static_cast<size_t>(index)];
            const std::string& chosen = &grid == &m_arch_grid && m_face_tab > 1 ? s.regions[static_cast<size_t>(m_face_tab - 1)] : s.face;
            m_renderer->fill_rect({x, y, cw - 6, ch - 6}, chosen == face ? gfx::Color{255, 255, 255, 120} : gfx::Color{20, 40, 90, 90});
            if (const gfx::Texture* t = face_thumbnail(face)) draw_fitted(*t, {x, y, cw - 6, ch - 6});
            if (index == grid.hovered) m_renderer->fill_rect({x, y, cw - 6, ch - 6}, {255, 255, 200, 50});
            continue;
        }
        const CasPart& part = *grid.items[static_cast<size_t>(index)];
        const bool worn = std::any_of(s.look.parts.begin(), s.look.parts.end(), [&](const SimLook::Part& p) { return p.key == part.key; });
        m_renderer->fill_rect({x, y, cw - 6, ch - 6}, worn ? gfx::Color{255, 255, 255, 120} : gfx::Color{20, 40, 90, 90});
        if (const gfx::Texture* t = thumbnail(part)) draw_fitted(*t, {x, y, cw - 6, ch - 6});
        if (index == grid.hovered) m_renderer->fill_rect({x, y, cw - 6, ch - 6}, {255, 255, 200, 50});
    }
}

void CreateASim::pick(Grid& grid, int cell)
{
    if (cell < 0 || cell >= grid.size()) return;
    if (!grid.overlays.empty()) {
        wear_overlay(grid.overlays[static_cast<size_t>(cell)]);
        if (m_sound) m_sound(ui::View::kDefaultClickSound);
        return;
    }
    if (&grid == &m_arch_grid && m_face_tab > 1) {
        // A region's archetype: picked again, it comes off.
        std::string& region = sim().regions[static_cast<size_t>(m_face_tab - 1)];
        const std::string& face = grid.faces[static_cast<size_t>(cell)];
        region = region == face ? std::string{} : face;
        rebuild_sim();
        if (m_sound) m_sound(ui::View::kDefaultClickSound);
        return;
    }
    if (!grid.faces.empty()) {
        set_face(grid.faces[static_cast<size_t>(cell)]);
        if (m_sound) m_sound(ui::View::kDefaultClickSound);
        return;
    }
    const CasPart& part = *grid.items[static_cast<size_t>(cell)];
    if (&grid == &m_hair_grid) put_on(cas::kHair, part);
    else put_on(m_clothes_slot, part);
    if (m_sound) m_sound(ui::View::kDefaultClickSound);
}

// ---------------------------------------------------------------- thumbnails

const gfx::Texture* CreateASim::thumbnail(const CasPart& part)
{
    auto it = m_thumbs.find(part.key);
    if (it == m_thumbs.end()) {
        m_thumbs[part.key] = {};
        m_thumb_queue.push_back(&part);
        return nullptr;
    }
    return it->second.texture.get();
}

void CreateASim::submit_thumb(ThumbJob job)
{
    if (!m_thumb_worker) m_thumb_worker = std::make_unique<ThumbWorker>(m_resources);
    m_thumb_worker->add(std::move(job));
}

void CreateASim::finish_thumb(const ThumbJob& job, const Model* model)
{
    constexpr int kSize = 128;
    Thumb* thumb = nullptr;
    if (job.face.empty()) {
        thumb = &m_thumbs[job.part];
    } else {
        if (job.generation != m_face_generation) return; // the Sim has changed since
        thumb = &m_face_thumbs[job.face];
    }
    if (!model) {
        thumb->failed = true;
        return;
    }
    // What's painted on the face (makeup, eyebrows, stubble) is pictured
    // close up on the face.
    bool close = false;
    if (job.face.starts_with("xmol:")) {
        const int o = std::atoi(job.face.c_str() + 5);
        if (o >= 0 && static_cast<size_t>(o) < m_overlays.size()) {
            const std::string& c = m_overlays[static_cast<size_t>(o)].category;
            close = c != "glasses" && c != "facialhair";
        }
    }
    if (close) {
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (const ModelMesh& mesh : model->meshes) {
            if (mesh.part != "face") continue;
            for (size_t v = 0; v + 2 < mesh.vertices.size(); v += 8) {
                for (size_t c = 0; c < 3; ++c) lo[c] = std::min(lo[c], mesh.vertices[v + c]), hi[c] = std::max(hi[c], mesh.vertices[v + c]);
            }
        }
        if (lo[0] < hi[0]) {
            // From the chin to the brows: the head's top is hair.
            Model framed = *model;
            const float h = hi[2] - lo[2];
            hi[2] = lo[2] + 0.78f * h;
            lo[2] = lo[2] + 0.08f * h;
            for (size_t c = 0; c < 3; ++c) framed.bounds_min[c] = lo[c], framed.bounds_max[c] = hi[c];
            auto rgba = snapshot(framed, false, kSize, 0.35f + std::numbers::pi_v<float>, job.tall);
            thumb->texture = m_renderer->create_texture(kSize, job.tall, rgba.data());
            return;
        }
    }
    auto rgba = snapshot(*model, job.head, kSize, 0.35f + std::numbers::pi_v<float>, job.tall);
    thumb->texture = m_renderer->create_texture(kSize, job.tall, rgba.data());
}

void CreateASim::render_thumbnails(int width, int height)
{
    // The models are built on the pictures' own thread; here they're drawn
    // into the corner of the back buffer before the frame itself and read
    // back, as many as fit in a few milliseconds.
    constexpr int kSize = 128;
    if (width < kSize * 2 || height < kSize * 2) return;
    const auto start = SDL_GetTicks();
    constexpr Uint64 kBudget = 4;

    // What's on screen and asked for: handed to the thread as asked.
    while (!m_thumb_queue.empty()) {
        const CasPart* part = m_thumb_queue.front();
        m_thumb_queue.pop_front();
        const CasSim& s = sim();
        // The part on a plain Sim of this age, gender and tone: hair with the
        // face, clothes on their own.
        ThumbJob job;
        job.part = part->key;
        job.look.age = s.look.age;
        job.look.gender = s.look.gender;
        job.look.skin_tone = s.look.skin_tone;
        const bool hair = part->outfit == cas::kHair;
        if (hair) {
            if (const CasPart* face = m_catalog.default_face(job.look.age, job.look.gender, job.look.skin_tone)) job.look.parts.push_back({"face", face->key});
        }
        const std::string cat = hair ? "hair" : part->outfit == cas::kTop ? "top" : part->outfit == cas::kBottom ? "bottom" : "body";
        job.look.parts.push_back({cat, part->key});
        // Seen from the front, as the Sim stands facing the camera, as tall
        // as the bin's cells are, so the picture keeps its shape.
        job.head = hair;
        if (static_cast<size_t>(m_current) < m_visuals.size()) job.idle = m_visuals[static_cast<size_t>(m_current)].idle;
        job.tall = std::clamp(static_cast<int>(std::lround(kSize / cell_aspect(hair ? m_hair_grid : m_clothes_grid))), kSize / 2, kSize * 2);
        submit_thumb(std::move(job));
    }

    // Built models, drawn.
    bool building = false;
    if (m_thumb_worker) building = m_thumb_worker->take(m_thumb_built);
    while (!m_thumb_built.empty() && SDL_GetTicks() - start < kBudget) {
        auto [job, model] = std::move(m_thumb_built.front());
        m_thumb_built.pop_front();
        finish_thumb(job, model.get());
    }

    // The head bin's pictures: the Sim's own head with each face, still
    // (drawn here: they reshape the Sim's own head), and with each makeup
    // (built on the thread).
    if (!m_household.empty() && static_cast<size_t>(m_current) < m_visuals.size()) {
        const Visual& v = m_visuals[static_cast<size_t>(m_current)];
        bool drew_face = false;
        for (size_t k = 0; k < m_face_thumb_queue.size() && v.model >= 0;) {
            const std::string face = m_face_thumb_queue[k];
            if (face.starts_with("xmol:")) {
                m_face_thumb_queue.erase(m_face_thumb_queue.begin() + static_cast<std::ptrdiff_t>(k));
                // The Sim's head wearing the overlay (or without, for none).
                const int o = std::atoi(face.c_str() + 5);
                ThumbJob job;
                job.face = face;
                job.generation = m_face_generation;
                job.look = m_household[static_cast<size_t>(m_current)].look;
                if (o < 0 || static_cast<size_t>(o) >= m_overlays.size()) continue;
                const Overlay& ov = m_overlays[static_cast<size_t>(o)];
                std::erase_if(job.look.parts, [&](const SimLook::Part& p) { return p.category == ov.category; });
                if (ov.key.type != 0) job.look.parts.push_back({ov.category, ov.key});
                job.head = true;
                job.idle = v.idle;
                // As tall as the cells of the grid it's in.
                const Grid* in = &m_overlay_grid;
                for (const Grid& g : m_makeup_grids) {
                    if (std::find(g.overlays.begin(), g.overlays.end(), o) != g.overlays.end()) in = &g;
                }
                job.tall = std::clamp(static_cast<int>(std::lround(kSize / cell_aspect(*in))), kSize / 2, kSize * 2);
                submit_thumb(std::move(job));
                continue;
            }
            // One face a frame, and only with time left over.
            if (drew_face || SDL_GetTicks() - start >= kBudget) {
                ++k;
                continue;
            }
            drew_face = true;
            m_face_thumb_queue.erase(m_face_thumb_queue.begin() + static_cast<std::ptrdiff_t>(k));
            // The Sim's head with just that face: no regions or sliders.
            Visual still;
            still.mesh = v.mesh;
            still.rig = v.rig;
            still.plain_positions = v.plain_positions;
            still.plain_normals = v.plain_normals;
            still.face_layout = v.face_layout;
            CasSim look;
            look.face = face;
            if (!apply_face(still, look)) {
                log::debug("Create a Sim: no picture of face {}", face);
                m_face_thumbs[face].failed = true;
                continue;
            }
            if (!still.rig.skeleton.bones.empty() && v.idle && v.idle->duration_ticks > 0) {
                const auto by_bone = joint_transforms(still.rig.skeleton, pose_skeleton(still.rig.skeleton, *v.idle, 0));
                for (size_t m = 0; m < still.mesh.meshes.size() && m < still.rig.meshes.size(); ++m) {
                    if (!still.rig.meshes[m].positions.empty()) skin_sim_mesh(still.rig.meshes[m], by_bone, still.mesh.meshes[m]);
                }
            }
            // Framed on the face (with room for the hair), which the posed
            // Sim turns the other way from a model as built.
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (size_t m = 0; m < still.mesh.meshes.size() && m < still.rig.meshes.size(); ++m) {
                if (still.mesh.meshes[m].part != "face") continue;
                const auto& p = still.rig.meshes[m].positions;
                for (size_t i = 0; i + 2 < p.size(); i += 3) {
                    for (size_t c = 0; c < 3; ++c) lo[c] = std::min(lo[c], p[i + c]), hi[c] = std::max(hi[c], p[i + c]);
                }
            }
            bool framed = false;
            if (lo[0] < hi[0]) {
                for (size_t c = 0; c < 3; ++c) {
                    const float pad = (hi[c] - lo[c]) * 0.2f;
                    still.mesh.bounds_min[c] = lo[c] - pad;
                    still.mesh.bounds_max[c] = hi[c] + pad;
                }
                framed = true;
            }
            const int tall = std::clamp(static_cast<int>(std::lround(kSize / cell_aspect(m_head_grid))), kSize / 2, kSize * 2);
            auto rgba = snapshot(still.mesh, !framed, kSize, 0.35f + std::numbers::pi_v<float>, tall);
            m_face_thumbs[face].texture = m_renderer->create_texture(kSize, tall, rgba.data());
        }
    }

    // With nothing on screen waiting, the bins' other pictures are made
    // ahead (the open step's first, from its page on), one at a time, so
    // they're there before they're asked for.
    const bool idle = !building && m_thumb_built.empty() && m_face_thumb_queue.empty();
    if (idle && !m_household.empty() && SDL_GetTicks() >= m_ahead_after) {
        Grid* order[] = {&m_hair_grid, &m_clothes_grid, &m_head_grid, &m_overlay_grid, &m_makeup_grids[0], &m_makeup_grids[1],
            &m_makeup_grids[2], &m_makeup_grids[3]};
        if (m_step == 1) std::swap(order[0], order[2]);
        if (m_step == 3) std::swap(order[0], order[3]), std::rotate(order + 1, order + 4, order + 8);
        if (m_step == 4) std::swap(order[0], order[1]);
        bool queued = false;
        for (Grid* g : order) {
            const int n = g->size();
            const int from = n ? (g->page * g->count_per_page()) % n : 0;
            for (int k = 0; k < n && !queued; ++k) {
                const size_t i = static_cast<size_t>((from + k) % n);
                if (i < g->items.size()) {
                    if (!m_thumbs.contains(g->items[i]->key)) thumbnail(*g->items[i]), queued = true;
                } else if (i - g->items.size() < g->faces.size()) {
                    const std::string& f = g->faces[i - g->items.size()];
                    if (!m_face_thumbs.contains(f)) face_thumbnail(f), queued = true;
                } else {
                    const std::string key = std::format("xmol:{}", g->overlays[i - g->items.size() - g->faces.size()]);
                    if (!m_face_thumbs.contains(key)) face_thumbnail(key), queued = true;
                }
            }
            if (queued) break;
        }
        // A face drawn ahead here costs this thread its time: those wait a
        // little between them.
        m_ahead_after = SDL_GetTicks() + 2 * (SDL_GetTicks() - start);
    }

    // The household buttons' pictures: each member's head.
    for (size_t i = 0; i < m_visuals.size(); ++i) {
        Visual& v = m_visuals[i];
        if (!v.portrait_due || v.model < 0) continue;
        v.portrait_due = false;
        v.portrait = snapshot(v.mesh, true, 64, 0.35f + std::numbers::pi_v<float>); // facing out, as the previews
        set_portrait(i);
    }
}

float CreateASim::cell_aspect(const Grid& grid) const
{
    if (!grid.area || grid.area->area.h <= 0 || grid.rows <= 0 || grid.columns <= 0) return 1.0f;
    const float cw = grid.area->area.w / static_cast<float>(grid.columns) - 6, ch = grid.area->area.h / static_cast<float>(grid.rows) - 6;
    return ch > 0 && cw > 0 ? cw / ch : 1.0f;
}

void CreateASim::draw_fitted(const gfx::Texture& t, const gfx::FRect& cell)
{
    const float a = t.height() > 0 ? static_cast<float>(t.width()) / static_cast<float>(t.height()) : 1.0f;
    float w = cell.w, h = cell.w / a;
    if (h > cell.h) h = cell.h, w = cell.h * a;
    m_renderer->draw(t, nullptr, {cell.x + (cell.w - w) / 2, cell.y + (cell.h - h) / 2, w, h});
}

std::vector<uint8_t> CreateASim::snapshot(const Model& model, bool head, int width, float yaw, int height)
{
    if (height <= 0) height = width;
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    m_thumb_renderer->clear();
    const int id = m_thumb_renderer->add(model);
    // Frame the head, or the whole model.
    float mn[3], mx[3];
    std::memcpy(mn, model.bounds_min, sizeof mn);
    std::memcpy(mx, model.bounds_max, sizeof mx);
    if (head) {
        // The top 45 cm, as wide as what's in it (not the arms below).
        mn[2] = std::max(mn[2], mx[2] - 0.45f);
        float lo[2] = {mx[0], mx[1]}, hi[2] = {mn[0], mn[1]};
        for (const ModelMesh& mesh : model.meshes) {
            for (size_t v = 0; v + 2 < mesh.vertices.size(); v += 8) {
                if (mesh.vertices[v + 2] < mn[2]) continue;
                for (int k = 0; k < 2; ++k) lo[k] = std::min(lo[k], mesh.vertices[v + k]), hi[k] = std::max(hi[k], mesh.vertices[v + k]);
            }
        }
        for (int k = 0; k < 2; ++k) {
            if (lo[k] <= hi[k]) mn[k] = lo[k], mx[k] = hi[k];
        }
    }
    const gfx::Vec3 center{(mn[0] + mx[0]) / 2, (mn[2] + mx[2]) / 2, -(mn[1] + mx[1]) / 2};
    // Its height in the picture's height, its width in the picture's width.
    const float extent = std::max({mx[2] - mn[2], (mx[0] - mn[0]) / aspect, 0.2f});
    gfx::OrbitCamera cam;
    cam.target = center;
    cam.yaw = yaw;
    cam.pitch = 0.08f;
    cam.fovy = 0.5f;
    cam.distance = extent * 0.62f / std::tan(cam.fovy / 2);
    gfx::Mat4 flip;
    flip.m[10] = -1;
    const gfx::Mat4 vp = cam.projection(aspect) * cam.view() * flip;
    gl::Viewport(0, 0, width, height);
    gl::Enable(gl::SCISSOR_TEST);
    gl::Scissor(0, 0, width, height);
    gl::ClearColor(0, 0, 0, 0);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    gfx::Lighting light;
    light.direction = {0.3f, 0.6f, 0.75f};
    m_thumb_renderer->draw(vp, {{id, gfx::Mat4::game_to_view()}}, light);
    const size_t row = static_cast<size_t>(width) * 4;
    std::vector<uint8_t> rgba(row * static_cast<size_t>(height)), flipped(rgba.size());
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    gl::ReadPixels(0, 0, width, height, gl::RGBA, gl::UNSIGNED_BYTE, rgba.data());
    gl::Disable(gl::SCISSOR_TEST);
    for (size_t y = 0; y < static_cast<size_t>(height); ++y) std::memcpy(&flipped[y * row], &rgba[(static_cast<size_t>(height) - 1 - y) * row], row);
    m_thumb_renderer->clear();
    return flipped;
}

// ---------------------------------------------------------------- input

void CreateASim::mouse_move(float px, float py)
{
    const float x = px / m_scale, y = py / m_scale;
    m_mouse_x = x;
    m_mouse_y = y;
    if (tree_mouse_move(x, y)) return;
    if (m_dragging) {
        m_sim_yaw += (x - m_drag_x) * 0.015f;
        m_drag_x = x;
    }
    m_main.view->on_mouse_move(x, y);
    if (!m_editing_sim) {
        for (Member& m : m_members) m.view->on_mouse_move(x, y);
        m_hair_grid.hovered = m_clothes_grid.hovered = -1;
        return;
    }
    m_steps[static_cast<size_t>(m_step)].view->on_mouse_move(x, y);
    m_hair_grid.hovered = m_step == 2 ? grid_cell_at(m_hair_grid, x, y) : -1;
    m_head_grid.hovered = m_step == 1 ? grid_cell_at(m_head_grid, x, y) : -1;
    m_overlay_grid.hovered = m_step == 3 ? grid_cell_at(m_overlay_grid, x, y) : -1;
    for (Grid& g : m_makeup_grids) g.hovered = m_step == 3 ? grid_cell_at(g, x, y) : -1;
    m_arch_grid.hovered = m_step == 2 ? grid_cell_at(m_arch_grid, x, y) : -1;
    m_mod_grid.hovered = m_step == 2 ? grid_cell_at(m_mod_grid, x, y) : -1;
    if (m_sliding >= 0) slide(x, y, false);
    m_clothes_grid.hovered = m_step == 4 ? grid_cell_at(m_clothes_grid, x, y) : -1;
}

void CreateASim::mouse_down(float px, float py, bool right)
{
    const float x = px / m_scale, y = py / m_scale;
    Panel& step = m_steps[static_cast<size_t>(m_step)];
    m_pressed_panel = nullptr;
    if (!right && tree_mouse_down(x, y)) return;
    m_pressed_member = -1;
    if (right) return;
    if (!m_editing_sim) {
        // The household buttons (and their flyouts) are over the main layout.
        for (size_t i = m_members.size(); i-- > 0;) {
            if (!m_members[i].view->covers(x, y)) continue;
            m_members[i].view->on_mouse_down(x, y);
            m_pressed_member = static_cast<int>(i);
            return;
        }
    }
    // The open step's panel is on top of the main layout.
    if (m_editing_sim && (step.view->covers(x, y) || grid_cell_at(m_hair_grid, x, y) >= 0 || grid_cell_at(m_clothes_grid, x, y) >= 0 ||
                            grid_cell_at(m_head_grid, x, y) >= 0 || grid_cell_at(m_overlay_grid, x, y) >= 0 ||
                            std::any_of(m_makeup_grids.begin(), m_makeup_grids.end(), [&](const Grid& g) { return grid_cell_at(g, x, y) >= 0; }) ||
                            grid_cell_at(m_arch_grid, x, y) >= 0 || grid_cell_at(m_mod_grid, x, y) >= 0)) {
        if (m_step == 2 && grid_cell_at(m_mod_grid, x, y) >= 0) {
            slide(x, y, true);
            return;
        }
        step.view->on_mouse_down(x, y);
        m_pressed_panel = &step;
    } else if (m_main.view->covers(x, y)) {
        m_main.view->on_mouse_down(x, y);
        m_pressed_panel = &m_main;
        // The rotate buttons turn the Sim while held.
        if (const ui::Element* hit = m_main.view->hovered()) {
            const std::string c = caption_of(*hit);
            if (c == "rotate sim clockwise") m_spin = -2.0f;
            if (c == "rotate sim counter-clockwise") m_spin = 2.0f;
        }
    } else {
        // Dragging on the Sim's side of the screen turns it.
        m_dragging = m_editing_sim;
        m_drag_x = x;
        m_editing = nullptr;
    }
}

void CreateASim::mouse_up(float px, float py, bool right)
{
    const float x = px / m_scale, y = py / m_scale;
    m_spin = 0;
    m_dragging = false;
    if (!right && tree_mouse_up(x, y)) return;
    if (!right && m_pressed_member >= 0 && static_cast<size_t>(m_pressed_member) < m_members.size()) {
        const size_t index = static_cast<size_t>(m_pressed_member);
        m_pressed_member = -1;
        ui::View& view = *m_members[index].view;
        if (view.on_mouse_up(x, y)) {
            if (const ui::Element* e = view.clicked()) click_member(index, *e);
        }
        return;
    }
    if (m_sliding >= 0) {
        m_sliding = -1;
        if (static_cast<size_t>(m_current) < m_visuals.size()) m_visuals[static_cast<size_t>(m_current)].portrait_due = true;
        return;
    }
    if (right || !m_pressed_panel) return;
    Panel& panel = *m_pressed_panel;
    m_pressed_panel = nullptr;
    if (&panel == &m_steps[2] && m_step == 2) {
        if (const int cell = grid_cell_at(m_arch_grid, x, y); cell >= 0) return pick(m_arch_grid, cell);
        if (const int cell = grid_cell_at(m_hair_grid, x, y); cell >= 0) return pick(m_hair_grid, cell);
    }
    if (&panel == &m_steps[4] && m_step == 4) {
        if (const int cell = grid_cell_at(m_clothes_grid, x, y); cell >= 0) return pick(m_clothes_grid, cell);
    }
    if (&panel == &m_steps[1] && m_step == 1) {
        if (const int cell = grid_cell_at(m_head_grid, x, y); cell >= 0) return pick(m_head_grid, cell);
    }
    if (&panel == &m_steps[3] && m_step == 3) {
        if (const int cell = grid_cell_at(m_overlay_grid, x, y); cell >= 0) return pick(m_overlay_grid, cell);
        for (Grid& g : m_makeup_grids) {
            if (const int cell = grid_cell_at(g, x, y); cell >= 0) return pick(g, cell);
        }
    }
    // The name fields are text boxes, not buttons: a click in one starts typing there.
    for (const char* field : {"Enter First Name", "Enter Family Name"}) {
        ui::Element* f = panel.view->find_caption(field);
        if (!f || f->clsid != "GZWinTextEdit" || !visible_in(*panel.view, f)) continue;
        float fx = 0, fy = 0;
        absolute(*f, fx, fy);
        fx += panel.x - panel.view->root()->area.x;
        fy += panel.y - panel.view->root()->area.y;
        if (x < fx || x > fx + f->area.w || y < fy || y > fy + f->area.h) continue;
        panel.view->on_mouse_up(x, y);
        m_editing = f;
        m_editing_panel = &panel;
        return refresh_panels();
    }
    if (panel.view->on_mouse_up(x, y)) {
        if (const ui::Element* e = panel.view->clicked()) click(panel, *e);
    } else if (&panel == &m_steps[5]) {
        // Personality bars are set by clicking along them.
        ui::View& six = *panel.view;
        for (int t = 0; t < 5; ++t) {
            ui::Element* bar = six.find_caption(kTraitBars[t]);
            if (!bar) continue;
            float bx = 0, by = 0;
            absolute(*bar, bx, by);
            bx += panel.x - six.root()->area.x;
            by += panel.y - six.root()->area.y;
            if (x < bx || x > bx + bar->area.w || y < by || y > by + bar->area.h) continue;
            CasSim& s = sim();
            int want = std::clamp(static_cast<int>(std::lround((x - bx - 6) / (bar->area.w - 12) * 10)), 0, 10);
            int others = 0;
            for (int o = 0; o < 5; ++o) others += o == t ? 0 : s.personality[static_cast<size_t>(o)];
            want = std::min(want, personality_total(s.look.age) - others);
            s.personality[static_cast<size_t>(t)] = std::max(0, want);
            // The Sim acts out the trait as it's set.
            react(static_cast<size_t>(m_current), t, s.personality[static_cast<size_t>(t)] >= 5);
            // The sign follows the personality: the nearest sign's preset.
            int best = 0, best_d = 1 << 30;
            for (int z = 0; z < 12; ++z) {
                int d = 0;
                for (int k = 0; k < 5; ++k) d += std::abs(kZodiac[static_cast<size_t>(z)][static_cast<size_t>(k)] - s.personality[static_cast<size_t>(k)]);
                if (d < best_d) best_d = d, best = z;
            }
            s.zodiac = best;
            refresh_panels();
            if (m_sound) m_sound(ui::View::kDefaultClickSound);
        }
    }
}

void CreateASim::mouse_wheel(float amount)
{
    m_zoom_goal = std::clamp(m_zoom_goal + amount * 0.15f, 0.0f, 1.0f);
}

void CreateASim::click(Panel& panel, const ui::Element& e)
{
    const std::string caption = caption_of(e);
    const std::string tip(e.get("tiptext").value_or(""));

    if (&panel == &m_main) {
        if (const ui::Element* wizard = m_main.view->find_caption("full wizard"); wizard && e.parent == wizard) {
            if (caption == "DONE!") return finish_edit(true);
            int i = 0;
            for (auto& b : wizard->children) {
                if (b.get() == &e) return show_step(i);
                if (b->clsid == "GZWinBtn" && caption_of(*b) != "DONE!") ++i;
            }
        }
        if (caption == "cancel changes") return finish_edit(false);
        if (tip == "Accept Family") {
            // A household needs a Sim and a family name.
            if (m_household.empty()) return;
            if (m_family_name.empty()) {
                m_editing = m_main.view->find_caption("Enter Family Name");
                m_editing_panel = &m_main;
                return refresh_panels();
            }
            m_result = Result::Accepted;
            log::info("Create a Sim: family \"{}\" accepted with {} Sim(s)", m_family_name, m_household.size());
            return;
        }
        if (caption == "family tree") {
            if (m_household.size() >= 2) open_tree();
            return;
        }
        if (tip == "Cancel Family") {
            m_result = Result::Cancelled;
            return;
        }
        if (caption == "zoom in") m_zoom_goal = std::min(1.0f, m_zoom_goal + 0.34f);
        if (caption == "zoom out") m_zoom_goal = std::max(0.0f, m_zoom_goal - 0.34f);
        if (caption == "Enter Family Name") {
            m_editing = const_cast<ui::Element*>(&e);
            m_editing_panel = &m_main;
        }
        return refresh_panels();
    }

    if (!m_editing_sim || m_household.empty()) return;
    CasSim& s = sim();
    // Step 1.
    if (&panel == &m_steps[0]) {
        if (tip == "Female") set_gender('f');
        else if (tip == "Male") set_gender('m');
        else if (tip == "Toddler") set_age('p');
        else if (tip == "Child") set_age('c');
        else if (tip == "Teenager") set_age('t');
        else if (tip == "Adult") set_age('a');
        else if (tip == "Elder") set_age('e');
        else if (tone_caption(e) > 0) set_skin_tone(tone_caption(e));
        else if (tip == "Randomize") randomize();
        else if (tip == "Fitness") s.fit = !s.fit;
        else if (tip == "Sim Bio") show(m_steps[0].view->find_caption("Biography"), !shown(m_steps[0].view->find_caption("Biography")));
        else if (caption == "Enter First Name") {
            m_editing = const_cast<ui::Element*>(&e);
            m_editing_panel = &panel;
        }
    }
    // Step 2: the head bin's pages.
    if (&panel == &m_steps[1]) {
        if (e.id == 0x4009 || tip == "Next") m_head_grid.page = (m_head_grid.page + 1) % m_head_grid.pages();
        if (e.id == 0x4008 || tip == "Previous") m_head_grid.page = (m_head_grid.page + m_head_grid.pages() - 1) % m_head_grid.pages();
    }
    // Step 4: the tabs, and the overlays' pages.
    if (&panel == &m_steps[3]) {
        if (e.id >= 0x6c6e0000 && e.id <= 0x6c6e0005) {
            m_cosmetics_tab = static_cast<int>(e.id - 0x6c6e0000);
            m_overlay_grid.page = 0;
            refresh_panels();
        }
        // The arrows and the remove button of the big grid, or of the
        // makeup row they're on.
        Grid* grid = &m_overlay_grid;
        std::string category = m_overlay_grid.overlays.empty() ? std::string() : m_overlays[static_cast<size_t>(m_overlay_grid.overlays.back())].category;
        constexpr const char* kRows[4] = {"eyeshadow", "eyeliner", "blush", "lipstick"};
        for (size_t r = 0; r < m_makeup_rows.size(); ++r) {
            if (m_makeup_rows[r] && e.parent == m_makeup_rows[r]) grid = &m_makeup_grids[r], category = kRows[r];
        }
        if (e.id == 0x4009 || tip == "Next") grid->page = (grid->page + 1) % grid->pages();
        if (e.id == 0x4008 || tip == "Previous") grid->page = (grid->page + grid->pages() - 1) % grid->pages();
        if (caption == "delete button" && category != "brows") wear_overlay(no_overlay(category));
    }
    // Step 3: its tabs, the face tabs' pages, hair colors and pages.
    if (&panel == &m_steps[2]) {
        for (size_t t = 0; t < kFaceTabs.size(); ++t) {
            if (e.id != kFaceTabs[t]) continue;
            m_face_tab = static_cast<int>(t);
            m_arch_grid.page = m_mod_grid.page = 0;
            // The face's tabs look at the face.
            if (m_face_tab > 0) m_zoom_goal = 1.0f;
            return refresh_panels();
        }
        auto inside = [&](const Grid& g) {
            if (!g.area) return false;
            ui::Element* panel_rect = panel.view->find(kFacePanels[static_cast<size_t>(m_face_tab)]);
            ui::Element* component = panel_rect ? panel_rect->find(&g == &m_arch_grid ? kArchetypeComponent : kModifierComponent) : nullptr;
            if (!component) return false;
            for (const auto& c : component->children) {
                if (c.get() == &e) return true;
            }
            return false;
        };
        for (Grid* g : {&m_arch_grid, &m_mod_grid}) {
            if (m_face_tab == 0 || !inside(*g)) continue;
            if (e.id == 0x4009) g->page = (g->page + 1) % g->pages();
            if (e.id == 0x4008) g->page = (g->page + g->pages() - 1) % g->pages();
            return;
        }
        if (tone_caption(e) > 0) set_hair_tone(tone_caption(e));
        if (tip == "Next") m_hair_grid.page = (m_hair_grid.page + 1) % m_hair_grid.pages();
        if (tip == "Previous") m_hair_grid.page = (m_hair_grid.page + m_hair_grid.pages() - 1) % m_hair_grid.pages();
    }
    // Step 5: categories, slots and pages.
    if (&panel == &m_steps[4]) {
        for (const ClothesCategory& c : kClothes) {
            if (tip == c.button) m_clothes_category = c.category;
        }
        if (tip == "Tops") m_clothes_slot = cas::kTop;
        if (tip == "Bottoms") m_clothes_slot = cas::kBottom;
        if (tip == "Outfits") m_clothes_slot = cas::kBody;
        if (tip == "Next") m_clothes_grid.page = (m_clothes_grid.page + 1) % m_clothes_grid.pages();
        if (tip == "Previous") m_clothes_grid.page = (m_clothes_grid.page + m_clothes_grid.pages() - 1) % m_clothes_grid.pages();
        // Show the outfit for the category being dressed.
        if (auto it = s.outfits.find(m_clothes_category); it != s.outfits.end() && !it->second.empty()) {
            std::erase_if(s.look.parts, [](const SimLook::Part& p) { return !worn_over_face(p.category); });
            s.look.parts.insert(s.look.parts.end(), it->second.begin(), it->second.end());
            rebuild_sim();
        }
    }
    // Step 6: zodiac and aspiration.
    if (&panel == &m_steps[5]) {
        for (int i = 0; i < 12; ++i) {
            if (caption == kZodiacNames[i]) set_zodiac(i);
        }
        for (const auto& [name, flag] : kAspirations) {
            if (caption == name) s.aspiration = flag;
        }
    }
    refresh_panels();
}

void CreateASim::accept_sim()
{
    // Each Sim wears an outfit for every category; fill in the ones not
    // picked with the first that fits.
    CasSim& s = sim();
    for (const ClothesCategory& c : kClothes) {
        auto& outfit = s.outfits[c.category];
        if (!outfit.empty()) continue;
        auto list = m_catalog.parts(cas::kBody, s.look.age, s.look.gender, c.category);
        if (!list.empty()) outfit.push_back({"body", list.front()->key});
    }
    if (s.aspiration == 0) s.aspiration = (s.look.age == 'p' || s.look.age == 'c') ? 64 : 2;
    log::info("Create a Sim: {} done ({}{}, tone {}, {} parts)", s.first_name.empty() ? "(unnamed)" : s.first_name, s.look.age,
        s.look.gender, s.look.skin_tone, s.look.parts.size());
}

void CreateASim::key_down(int keycode, bool ctrl)
{
    (void)ctrl;
    if (m_tree_open) {
        // Enter accepts and Esc cancels the open dialog.
        const bool accept = keycode == SDLK_RETURN || keycode == SDLK_KP_ENTER;
        if (accept || keycode == SDLK_ESCAPE) {
            if (m_relation_open) close_relation(accept);
            else close_tree(accept);
        }
        return;
    }
    if (!m_editing) {
        if (keycode == SDLK_EQUALS || keycode == SDLK_KP_PLUS) mouse_wheel(1);
        if (keycode == SDLK_MINUS || keycode == SDLK_KP_MINUS) mouse_wheel(-1);
        return;
    }
    std::string& text = m_editing_panel == &m_main && caption_of(*m_editing) == "Enter Family Name" ? m_family_name : sim().first_name;
    if (keycode == SDLK_BACKSPACE && !text.empty()) {
        // Remove one UTF-8 character.
        size_t n = text.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
        text.erase(n);
    } else if (keycode == SDLK_RETURN || keycode == SDLK_KP_ENTER || keycode == SDLK_ESCAPE || keycode == SDLK_TAB) {
        m_editing = nullptr;
    }
    refresh_panels();
}

void CreateASim::text_input(const char* utf8)
{
    if (!m_editing || !utf8) return;
    std::string& text = m_editing_panel == &m_main && caption_of(*m_editing) == "Enter Family Name" ? m_family_name : sim().first_name;
    if (text.size() < 32) text += utf8;
    refresh_panels();
}

void CreateASim::draw_text_cursor()
{
    if (!m_editing || !m_font || std::fmod(m_blink, 0.75) > 0.5) return;
    float x = 0, y = 0;
    absolute(*m_editing, x, y);
    Panel& p = *m_editing_panel;
    const ui::Element* root = p.view->root();
    x += p.x - root->area.x;
    y += p.y - root->area.y;
    const std::string& text = m_editing_panel == &m_main && caption_of(*m_editing) == "Enter Family Name" ? m_family_name : sim().first_name;
    // Measured in the field's own font and size, as the view draws it.
    const std::string_view style = m_editing->get("font").value_or("");
    ui::Font* font = m_styles && m_styles->font(style) ? m_styles->font(style) : m_font;
    const float size = m_styles ? m_styles->size(style, 12.0f) : 12.0f;
    const float tw = font->measure(text, size);
    // After the text, where the view puts it: centred, or from the left gutter.
    const auto gutters = m_editing->get_numbers("gutters");
    const bool centred = m_editing->get("align").value_or("lefttop").starts_with("center");
    const float cx = centred ? x + (m_editing->area.w + tw) / 2 + 1 : x + (gutters.empty() ? 0.0f : gutters[0]) + tw + 1;
    m_renderer->fill_rect({cx, y + 4, 1.5f, m_editing->area.h - 8}, {40, 40, 60, 255});
}

// ---------------------------------------------------------------- personality

void CreateASim::draw_personality(const ui::Element& e, float x, float y, float w, float h)
{
    // Each bar is the game's three layers: empty pips, lit pips and their
    // outline. The lit layer is hidden (see load) and its pips are drawn here
    // over the empty ones, as many as the points, below the outline.
    (void)w;
    (void)h;
    if (!e.parent || e.parent->children.empty() || e.parent->children.front().get() != &e) return;
    const std::string bar = caption_of(*e.parent);
    const CasSim& s = sim();
    const gfx::Color lit{0, 255, 255, 255};
    for (int t = 0; t < 5; ++t) {
        if (bar != kTraitBars[t]) continue;
        const int v = std::clamp(s.personality[static_cast<size_t>(t)], 0, 10);
        for (int i = 0; i < v; ++i) m_renderer->fill_rect({x + 1 + 9.0f * static_cast<float>(i), y + 1, 6, 12}, lit);
    }
    if (bar == "total") {
        // Points left to spend, lit from the bottom.
        int used = 0;
        for (int v : s.personality) used += v;
        const int left = std::clamp(personality_total(s.look.age) - used, 0, 25);
        for (int k = 0; k < left; ++k) m_renderer->fill_rect({x + 1, y + 1 + 7.0f * static_cast<float>(24 - k), 15, 4}, lit);
    }
}

// ---------------------------------------------------------------- frame

void CreateASim::update(double dt)
{
    m_time += dt;
    m_blink += dt;
    m_sim_yaw += m_spin * static_cast<float>(dt);
    m_zoom += (m_zoom_goal - m_zoom) * std::min(1.0f, static_cast<float>(dt) * 6.0f);
}

namespace {

const char* kMirrorVS = R"(#version 450 core
layout(location = 0) in vec3 position;
uniform mat4 u_vp;
void main() { gl_Position = u_vp * vec4(position, 1.0); }
)";

// The reflection was drawn for the same pixels the glass covers (taken by
// where they are across the window, so a picture of another size still lines up).
const char* kMirrorFS = R"(#version 450 core
uniform sampler2D u_reflection;
uniform vec2 u_size;
out vec4 color;
void main()
{
    vec3 c = texture(u_reflection, clamp(gl_FragCoord.xy / u_size, vec2(0.0), vec2(1.0))).rgb;
    color = vec4(c * 0.88 + vec3(0.03, 0.035, 0.04), 1.0);
}
)";

} // namespace

bool CreateASim::prepare_mirror(int width, int height)
{
    Mirror& m = m_mirror;
    if (m.failed || width <= 0 || height <= 0) return false;
    if (!m.program) {
        std::string error;
        m.program = gfx::compile_program(kMirrorVS, kMirrorFS, error);
        if (!m.program) {
            log::warn("Create a Sim: no mirror: {}", error);
            m.failed = true;
            return false;
        }
        gl::GenVertexArrays(1, &m.vao);
        gl::GenBuffers(1, &m.vbo);
        gl::BindVertexArray(m.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, m.vbo);
        gl::BufferData(gl::ARRAY_BUFFER, 6 * 3 * sizeof(float), nullptr, gl::STREAM_DRAW);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, 3 * sizeof(float), nullptr);
        gl::BindVertexArray(0);
        gl::GenFramebuffers(1, &m.framebuffer);
        gl::GenTextures(1, &m.color);
        gl::GenRenderbuffers(1, &m.depth);
    }
    if (m.width != width || m.height != height) {
        m.width = width;
        m.height = height;
        gl::BindTexture(gl::TEXTURE_2D, m.color);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAX_LEVEL, 0);
        gl::BindTexture(gl::TEXTURE_2D, 0);
        gl::BindRenderbuffer(gl::RENDERBUFFER, m.depth);
        gl::RenderbufferStorage(gl::RENDERBUFFER, gl::DEPTH_COMPONENT24, width, height);
        gl::BindRenderbuffer(gl::RENDERBUFFER, 0);
        gl::BindFramebuffer(gl::FRAMEBUFFER, m.framebuffer);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, m.color, 0);
        gl::FramebufferRenderbuffer(gl::FRAMEBUFFER, gl::DEPTH_ATTACHMENT, gl::RENDERBUFFER, m.depth);
        const bool complete = gl::CheckFramebufferStatus(gl::FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        if (!complete) {
            log::warn("Create a Sim: no mirror: its picture can't be drawn to");
            release_mirror();
            m.failed = true;
            return false;
        }
    }
    return true;
}

void CreateASim::release_mirror()
{
    Mirror& m = m_mirror;
    if (m.framebuffer) gl::DeleteFramebuffers(1, &m.framebuffer);
    if (m.color) gl::DeleteTextures(1, &m.color);
    if (m.depth) gl::DeleteRenderbuffers(1, &m.depth);
    if (m.vbo) gl::DeleteBuffers(1, &m.vbo);
    if (m.vao) gl::DeleteVertexArrays(1, &m.vao);
    if (m.program) gl::DeleteProgram(m.program);
    m.framebuffer = m.color = m.depth = m.vbo = m.vao = m.program = 0;
    m.width = m.height = 0;
}

void CreateASim::draw_mirror_glass(const gfx::Mat4& vp, int width, int height)
{
    Mirror& m = m_mirror;
    const gfx::Vec3* c = m.corners;
    const gfx::Vec3 tri[6] = {c[0], c[1], c[2], c[0], c[2], c[3]};
    float data[18];
    for (int i = 0; i < 6; ++i) data[i * 3] = tri[i].x, data[i * 3 + 1] = tri[i].y, data[i * 3 + 2] = tri[i].z;
    gl::UseProgram(m.program);
    gl::UniformMatrix4fv(gl::GetUniformLocation(m.program, "u_vp"), 1, gl::FALSE_, vp.m);
    gl::Uniform1i(gl::GetUniformLocation(m.program, "u_reflection"), 0);
    gl::Uniform2f(gl::GetUniformLocation(m.program, "u_size"), static_cast<float>(width), static_cast<float>(height));
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, m.color);
    gl::BindVertexArray(m.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, m.vbo);
    gl::BufferSubData(gl::ARRAY_BUFFER, 0, sizeof data, data);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // The glass lies on the mirror's own backing: drawn a little nearer, so
    // the two don't take turns showing (on some graphics cards they flicker).
    gl::Enable(gl::POLYGON_OFFSET_FILL);
    gl::PolygonOffset(-2.0f, -8.0f);
    gl::DrawArrays(gl::TRIANGLES, 0, 6);
    gl::Disable(gl::POLYGON_OFFSET_FILL);
    gl::PolygonOffset(0.0f, 0.0f);
    gl::BindVertexArray(0);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::UseProgram(0);
}

void CreateASim::draw_reflection(const gfx::Mat4& vp, const gfx::Vec3& eye, const std::vector<gfx::ModelInstance>& instances, int width, int height)
{
    // The glass's plane, facing the camera.
    const gfx::Vec3* c = m_mirror.corners;
    const gfx::Vec3 u = c[1] - c[0], v = c[3] - c[0];
    gfx::Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const float len = std::sqrt(gfx::dot(n, n));
    if (len < 1e-6f) return;
    n = n * (1 / len);
    float d = gfx::dot(n, c[0]);
    if (gfx::dot(n, eye) < d) n = n * -1, d = -d;
    // Everything seen through it is the room reflected in that plane...
    gfx::Mat4 reflect;
    const float nn[3] = {n.x, n.y, n.z};
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) reflect.m[col * 4 + row] = (col == row ? 1.0f : 0.0f) - 2 * nn[row] * nn[col];
    }
    for (int row = 0; row < 3; ++row) reflect.m[12 + row] = 2 * d * nn[row];
    gfx::Mat4 m = vp * reflect;
    // ...as far as the glass: the near plane moved onto it, so what's
    // behind the mirror doesn't show in front of it.
    const gfx::Mat4 inv = m.inverse();
    // The plane is set a few centimetres into the room: the mirror's own
    // backing lies just behind the glass, and seen from the reflected side
    // it would cover the whole reflection (or flicker with it).
    constexpr float kPastBacking = 0.05f;
    const float plane[4] = {n.x, n.y, n.z, -(d + kPastBacking)};
    float clip[4];
    for (int i = 0; i < 4; ++i) {
        clip[i] = 0;
        for (int j = 0; j < 4; ++j) clip[i] += inv.m[i * 4 + j] * plane[j];
    }
    const float corner[4] = {clip[0] < 0 ? -1.0f : 1.0f, clip[1] < 0 ? -1.0f : 1.0f, 1, 1};
    float q[4];
    for (int row = 0; row < 4; ++row) {
        q[row] = 0;
        for (int k = 0; k < 4; ++k) q[row] += inv.m[k * 4 + row] * corner[k];
    }
    float wq = 0, pq = 0;
    for (int k = 0; k < 4; ++k) wq += m.m[k * 4 + 3] * q[k], pq += plane[k] * q[k];
    if (std::abs(pq) > 1e-9f) {
        const float scale = 2 * wq / pq;
        for (int k = 0; k < 4; ++k) m.m[k * 4 + 2] = plane[k] * scale - m.m[k * 4 + 3];
    }
    std::vector<gfx::ModelInstance> seen = instances;
    seen.erase(seen.begin() + m_mirror.instance);
    gl::BindFramebuffer(gl::FRAMEBUFFER, m_mirror.framebuffer);
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(0.62f, 0.72f, 0.86f, 1);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    gl::FrontFace(gl::CW); // a reflection turns every triangle over
    m_scene.draw(m, seen, m_light);
    gl::FrontFace(gl::CCW);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::Viewport(0, 0, width, height);
}

void CreateASim::draw_scene(int width, int height)
{
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(0.62f, 0.72f, 0.86f, 1);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f;
    gfx::Mat4 flip;
    flip.m[10] = -1;
    gfx::Mat4 vp;
    auto camera = [&](gfx::Vec3 eye, gfx::Vec3 forward, gfx::Vec3 up, float fov_degrees) {
        // The game's fields of view are across the window's width, which
        // frames the shot as the game does up to 16:9. A wider window keeps
        // that 16:9 shot at its left, under the layouts, and shows more of
        // the room to the right rather than cropping the Sim.
        constexpr float kWidest = 16.0f / 9.0f;
        const float frame = std::min(aspect, kWidest);
        const float fovy = 2 * std::atan(std::tan(fov_degrees * std::numbers::pi_v<float> / 360.0f) / frame);
        const float shift = (frame - aspect) / aspect; // the frame's centre moved left, in clip space
        const gfx::Vec3 e = to_scene(eye);
        const gfx::Mat4 proj = gfx::Mat4::perspective(fovy, aspect, 0.1f, 400.0f);
        return gfx::Mat4::translation(shift, 0, 0) * proj * gfx::Mat4::look_at(e, e + to_scene(forward), to_scene(up)) * flip;
    };
    std::vector<gfx::ModelInstance> instances = m_instances;
    const float time = static_cast<float>(m_time);
    bool mirrored = false;
    m_light.direction = {0.35f, 0.7f, 0.6f};
    m_light.sun = {0.6f, 0.6f, 0.58f};
    m_light.ambient = {0.5f, 0.5f, 0.52f};

    if (!m_editing_sim && !m_household.empty() && m_family_camera.found && !m_family_marks.empty()) {
        // The household together, each on a mark.
        vp = camera(m_family_camera.eye, m_family_camera.forward, m_family_camera.up, 30.0f);
        for (size_t i = 0; i < m_visuals.size() && i < m_family_marks.size(); ++i) {
            pose(i, m_family_marks[i].second, m_family_marks[i].first, time, instances);
        }
    } else {
        const char age = m_household.empty() ? 'a' : sim().look.age;
        const size_t a = age == 'p' || age == 'b' ? 0 : age == 'c' ? 1 : age == 't' ? 2 : 3;
        const Camera& body = m_cameras[a][0].found ? m_cameras[a][0] : m_cameras[3][0];
        const Camera& face = m_cameras[a][1].found ? m_cameras[a][1] : m_cameras[3][1];
        const gfx::Vec3 at = m_has_stand ? m_stand : m_podium;
        if (body.found && face.found) {
            // Between the game's whole-body and face cameras.
            const float k = m_zoom;
            auto mix = [k](gfx::Vec3 x, gfx::Vec3 y) { return x * (1 - k) + y * k; };
            vp = camera(mix(body.eye, face.eye), gfx::normalize(mix(body.forward, face.forward)), mix(body.up, face.up), 54.0f);
        } else {
            gfx::OrbitCamera cam;
            cam.fovy = 0.7f;
            cam.target = to_scene({at.x, at.y, at.z + 1.0f});
            cam.pitch = 0.05f;
            cam.distance = 4;
            vp = cam.projection(aspect) * cam.view() * flip;
        }
        if (m_editing_sim && static_cast<size_t>(m_current) < m_visuals.size()) pose(static_cast<size_t>(m_current), m_sim_yaw, at, time, instances);
        if (m_reflections && body.found && face.found && m_mirror.instance >= 0 && static_cast<size_t>(m_mirror.instance) < instances.size() &&
            prepare_mirror(width, height)) {
            mirrored = true;
            const gfx::Vec3 eye_game = body.eye * (1 - m_zoom) + face.eye * m_zoom;
            const float* g = gfx::Mat4::game_to_view().m;
            const gfx::Vec3 eye{g[0] * eye_game.x + g[4] * eye_game.y + g[8] * eye_game.z + g[12],
                g[1] * eye_game.x + g[5] * eye_game.y + g[9] * eye_game.z + g[13], g[2] * eye_game.x + g[6] * eye_game.y + g[10] * eye_game.z + g[14]};
            draw_reflection(vp, eye, instances, width, height);
        }
    }
    if (mirrored) {
        // The glass shows the reflection instead of its own grey.
        instances.erase(instances.begin() + m_mirror.instance);
        m_scene.draw(vp, instances, m_light);
        draw_mirror_glass(vp, width, height);
    } else {
        m_scene.draw(vp, instances, m_light);
    }
}

void CreateASim::draw_hover_card()
{
    if (!m_editing_sim || m_tree_open || m_step != 5) return;
    Panel& step = m_steps[5];
    const ui::Element* over = step.view->hovered();
    if (!over) return;
    auto text_of = [](std::string t) {
        std::erase(t, '\r');
        for (auto [from, to] : {std::pair{"&amp;", "&"}, {"&apos;", "'"}, {"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}}) {
            for (size_t at; (at = t.find(from)) != std::string::npos;) t.replace(at, std::strlen(from), to);
        }
        while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
        return t;
    };
    // The lines `text` wraps to in `e`'s box, as View draws it.
    auto lines_in = [&](const ui::Element& e, const std::string& text) {
        const float size = m_styles ? m_styles->size(e.get("font").value_or(""), 12.0f) : 12.0f;
        const auto gutters = e.get_numbers("gutters");
        const float room = e.area.w - 2 * (gutters.empty() ? 0.0f : gutters[0]);
        int lines = 0;
        std::string_view rest = text;
        while (true) {
            const size_t nl = rest.find('\n');
            std::string_view line = rest.substr(0, nl);
            while (m_font && room > 0 && m_font->measure(line, size) > room) {
                size_t cut = std::string_view::npos;
                for (size_t sp = line.find(' '); sp != std::string_view::npos; sp = line.find(' ', sp + 1)) {
                    if (m_font->measure(line.substr(0, sp), size) > room) break;
                    cut = sp;
                }
                if (cut == std::string_view::npos) cut = line.find(' ');
                if (cut == std::string_view::npos) break;
                ++lines;
                line.remove_prefix(cut + 1);
            }
            ++lines;
            if (nl == std::string_view::npos) break;
            rest.remove_prefix(nl + 1);
        }
        return std::pair{lines, m_font ? m_font->line_height(size) : size};
    };

    Panel* card = nullptr;
    // An aspiration: the game's name and description for it.
    int flag = 0;
    for (const auto& [caption, f] : kAspirations) {
        if (caption_of(*over) == caption) flag = f;
    }
    if (flag && m_aspiration_card.view) {
        // The descriptions' places in the aspirations' text list.
        int index = 0;
        switch (flag) {
        case 2: index = 1; break;  // family
        case 16: index = 2; break; // popularity
        case 4: index = 3; break;  // fortune
        case 32: index = 4; break; // knowledge
        case 1: index = 6; break;  // romance
        case 64: index = 7; break; // grow up
        }
        // The aspirations' text list: the layouts name it by its package's
        // group, and the package keeps it under its own (0xFFFFFFFF), which
        // another package's list shares (the build tips), so each package's
        // own is looked at, for the one whose ninth line names an aspiration.
        if (!m_aspiration_texts_read) {
            m_aspiration_texts_read = true;
            for (const auto& package : m_resources.packages()) {
                for (uint32_t group : {0x7F96C284u, 0xFFFFFFFFu}) {
                    const DbpfEntry* entry = package->find(ResourceKey{type_ids::TextList, group, 0x91, 0});
                    if (!entry) continue;
                    std::string error;
                    auto data = package->read(*entry, error);
                    auto table = data ? StringTable::parse(*data, error) : std::nullopt;
                    if (table && table->get(8, 1).value_or("").find("Aspiration") != std::string::npos) m_aspiration_texts = std::move(table);
                }
            }
            if (!m_aspiration_texts) log::debug("Create a Sim: the aspirations' descriptions weren't found");
        }
        const std::string description = m_aspiration_texts ? m_aspiration_texts->get(static_cast<size_t>(index - 1), m_language).value_or("") : "";
        ui::View& v = *m_aspiration_card.view;
        ui::Element* root = v.root();
        ui::Element* title = v.find(0xA4);
        ui::Element* body = v.find(0xA5);
        if (!root || !title || !body) return;
        v.set_text(title, step.view->caption(*over));
        v.set_text(body, text_of(description));
        // The card grows to its description. The wants it would list below
        // aren't read yet, so that part stays hidden.
        const auto [lines, lh] = lines_in(*body, text_of(description));
        body->area.h = static_cast<float>(lines) * lh + 12;
        show(v.find(0xA3), false);
        const float h = body->area.y + body->area.h + 14;
        root->area.h = h;
        if (ui::Element* back = v.find(0x1)) back->area.h = h;
        card = &m_aspiration_card;
    } else if (m_trait_card.view) {
        // A personality trait: its tip holds "Name|Description|||card".
        const std::string tip = std::string(over->get("tiptext").value_or(""));
        const size_t bar = tip.find('|');
        if (bar == std::string::npos || tip.find("0xcb980e90") == std::string::npos) return;
        const size_t end = tip.find("|||");
        ui::View& v = *m_trait_card.view;
        ui::Element* title = v.find(0xA1);
        ui::Element* body = v.find(0xA2);
        if (!title || !body) return;
        v.set_text(title, text_of(tip.substr(0, bar)));
        v.set_text(body, text_of(tip.substr(bar + 1, end == std::string::npos ? std::string::npos : end - bar - 1)));
        card = &m_trait_card;
    }
    if (!card || !card->view->root()) return;
    // Beside the panel, level with what the mouse is over.
    const ui::Element& root = *card->view->root();
    float ex = 0, ey = 0;
    absolute(*over, ex, ey);
    const float top = step.y + ey - step.view->root()->area.y;
    card->x = step.x - root.area.w - 4;
    card->y = std::clamp(top - 20, 4.0f, std::max(4.0f, m_logical_h - root.area.h - 4));
    card->view->draw_at(card->x, card->y);
}

void CreateASim::draw(int width, int height)
{
    if (!m_loaded) return;
    if (width != m_width || height != m_height) {
        m_width = width;
        m_height = height;
        layout_scale(width, height, m_scale, m_logical_w, m_logical_h);
        lay_out(m_logical_w, m_logical_h);
        if (m_tree_open) lay_out_tree();
    }
    render_thumbnails(width, height);
    draw_scene(width, height);

    const float lw = m_renderer->logical_width(), lh = m_renderer->logical_height();
    m_renderer->set_logical_size(m_logical_w, m_logical_h);
    m_renderer->begin(width, height);
    m_main.view->draw_at(m_main.x, m_main.y);
    if (m_editing_sim) {
        Panel& step = m_steps[static_cast<size_t>(m_step)];
        step.view->draw_at(step.x, step.y);
    } else {
        for (Member& m : m_members) m.view->draw_at(m.x, m.y);
    }
    if (m_tree_open) draw_tree();
    draw_hover_card();
    m_renderer->flush();
    m_renderer->set_logical_size(lw, lh);
}

} // namespace genie
