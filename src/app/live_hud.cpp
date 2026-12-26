#include "app/live_hud.h"

#include "app/options_pages.h"
#include "content/dbpf.h"
#include "content/image.h"
#include "content/neighborhood_households.h"
#include "content/string_table.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>

namespace genie {
namespace {

// The game's layouts for live mode, in ui.package (1024x768 set).
constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kPuck = 0x4905F85B;
constexpr uint32_t kSimPanel = 0x49060005;
constexpr uint32_t kNeedsPanel = 0x49064905;
constexpr uint32_t kWantsPanel = 0x49064900;
constexpr uint32_t kFamilyMember = 0x4906500A;
// The Sim panel's other tabs' panels.
constexpr uint32_t kRelationsPanel = 0x49065002;
constexpr uint32_t kRelationCell = 0x49065005;
constexpr uint32_t kCareerPanel = 0x49065003;
constexpr uint32_t kSimologyPanel = 0x49064820;
constexpr uint32_t kRewardsPanel = 0x49064800;
// Options, and the Buy and Build modes' panels.
constexpr uint32_t kOptionsPanel = 0x49060001;
constexpr uint32_t kBuyPanel = 0x49060004;
constexpr uint32_t kBuildPanel = 0x49060003;
// The group of Build mode's tool pictures (userToolProxies.txt, walls.txt).
constexpr uint32_t kToolThumbnailGroup = 0x499DB772;
// The Smooth Terrain Tool has no picture in ui.package: one is drawn for it.
constexpr uint32_t kSmoothToolThumbnail = 0xe92613FF;
// The puck's buttons.
// The Wall Display button: four buttons in one place (walls down, cutaway,
// up, roof), and the flyout of the four that a click on it opens.
constexpr uint32_t kWallsButton = 0x00001100, kWallsFlyout = 0x00004000;
constexpr uint32_t kLiveButton = 0x37d97b25, kBuyButton = 0x67d97b2a, kBuildButton = 0x77d97b28, kOptionsButton = 0x67d97b2f,
                   kStoryButton = 0x27d97b2d, kSnapshotButton = 0x00006000, kVideoButton = 0x00005000;

// The anchor the game places a panel by ("4bdeffaa:bl": its bottom left),
// in the layout's coordinates from its root's top left.
std::optional<std::pair<float, float>> anchor(ui::View& view)
{
    ui::Element* root = view.root();
    if (!root) return std::nullopt;
    for (auto& c : root->children) {
        if (c->get("caption").value_or("") == "4bdeffaa:bl") return std::pair{c->area.x, c->area.y};
    }
    return std::nullopt;
}
constexpr size_t kRelationColumns = 6;
// The game's own words for an empty inventory (later expansion packs' text;
// the base game's files have none).
constexpr std::string_view kEmptyInventory =
    "Your Sim's inventory is currently empty. You can place objects into your inventory by clicking upon the Hand Tool (H) "
    "and dragging an object into the inventory panel or press (I)."; // the collapsed panel's kCollapsedColumns

// The part of each tab's panel that shows (its layout holds other states
// beside it), in the layout's own coordinates from its root's top left.
struct PanelBox {
    float x, y, w, h;
};

void show(ui::Element* e, bool shown)
{
    if (e) e->set("winflag_visible", shown ? "yes" : "no");
}

ui::Element* find_tip(ui::Element& e, std::string_view tip)
{
    if (e.get("tiptext").value_or("") == tip) return &e;
    for (auto& c : e.children) {
        if (ui::Element* f = find_tip(*c, tip)) return f;
    }
    return nullptr;
}

ui::Element* child_caption(ui::Element* parent, std::string_view caption)
{
    if (!parent) return nullptr;
    for (auto& c : parent->children) {
        if (c->get("caption").value_or("") == caption) return c.get();
    }
    return nullptr;
}

// "§1,234,567"
std::string money(int64_t v)
{
    std::string digits = std::to_string(v < 0 ? -v : v);
    std::string out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return std::string(v < 0 ? "-" : "") + "\xC2\xA7" + out;
}

// Buy mode's sub-category buttons (0xb?x0) and the function sub-sort bits
// each shows; "All" shows every one.
uint16_t buy_subsort_of(uint32_t button)
{
    switch (button) {
    // Seating: dining chairs, living chairs, sofas, beds, recliners.
    case 0xb120: return 0x01; case 0xb130: return 0x02; case 0xb140: return 0x04; case 0xb150: return 0x08; case 0xb180: return 0x10;
    // Surfaces: counters, tables, end tables, desks, coffee tables.
    case 0xb220: return 0x01; case 0xb230: return 0x02; case 0xb240: return 0x04; case 0xb250: return 0x08; case 0xb280: return 0x10;
    // Appliances: cooking, refrigerators, small, large.
    case 0xb320: return 0x01; case 0xb330: return 0x02; case 0xb340: return 0x04; case 0xb350: return 0x08;
    // Electronics: entertainment, TVs and computers, audio, small.
    case 0xb420: return 0x01; case 0xb430: return 0x02; case 0xb440: return 0x04; case 0xb450: return 0x08;
    // Plumbing: toilets, showers and tubs, sinks, hot tubs.
    case 0xb520: return 0x01; case 0xb530: return 0x02; case 0xb540: return 0x04; case 0xb550: return 0x08;
    // Decorative: wall hangings, sculptures, rugs, plants, mirrors, curtains.
    case 0xb620: return 0x01; case 0xb630: return 0x02; case 0xb690: return 0x04; case 0xb650: return 0x08; case 0xb680: return 0x10; case 0xb640: return 0x20;
    // Miscellaneous: dressers, party, children.
    case 0xb750: return 0x02; case 0xb740: return 0x08; case 0xb760: return 0x10;
    // Lighting: table, floor, wall, hanging, outdoor.
    case 0xb820: return 0x01; case 0xb830: return 0x02; case 0xb850: return 0x04; case 0xb840: return 0x08; case 0xb880: return 0x10;
    // Hobbies: creativity, knowledge, exercise, recreation.
    case 0xb920: return 0x01; case 0xb940: return 0x02; case 0xb950: return 0x04; case 0xb980: return 0x08;
    // Each category's Miscellaneous.
    case 0xb160: case 0xb260: case 0xb360: case 0xb460: case 0xb560: case 0xb660: case 0xb770: case 0xb860: case 0xb960: return 0x80;
    default: return 0xFFFF;
    }
}

// Buy mode's room buttons (0xc?00) and the room each shows.
uint16_t buy_room_of(uint32_t button)
{
    switch (button) {
    case 0xc100: return buy_room::Living;
    case 0xc200: return buy_room::Dining;
    case 0xc300: return buy_room::Outside;
    case 0xc400: return buy_room::Misc;
    case 0xc500: return buy_room::Study;
    case 0xc600: return buy_room::Bedroom;
    case 0xc700: return buy_room::Kitchen;
    case 0xc800: return buy_room::Kids;
    case 0xc900: return buy_room::Bathroom;
    default: return 0;
    }
}

// The floor and wall coverings' sub-category buttons and the sub-sort each shows.
std::string_view covering_subsort_of(uint32_t button)
{
    switch (button) {
    case 0xb420: return "stone"; case 0xb430: return "brick"; case 0xb440: return "wood"; case 0xb450: return "carpet";
    case 0xb460: return "tile"; case 0xb470: return "lino"; case 0xb480: return "poured"; case 0xb490: return "other";
    case 0xb520: return "brick"; case 0xb530: return "masonry"; case 0xb540: return "siding"; case 0xb550: return "poured";
    case 0xb560: return "paint"; case 0xb570: return "wallpaper"; case 0xb580: return "tile"; case 0xb590: return "paneling";
    default: return {};
    }
}

// Whether Build mode's catalog shows `it` with category `category` (0xa?00)
// open and sub-category `sub` (0xb?x0) picked, 0 for all of it.
bool build_shows(const BuyItem& it, uint32_t category, uint32_t sub)
{
    using K = BuyItem::Kind;
    if (!it.build) return false;
    auto object = [&](uint16_t type, uint16_t bits) { return it.kind == K::Object && it.build_type == type && (it.build_subsort & bits); };
    const bool fireplace = it.kind == K::Object && it.build_type == 0;
    switch (category) {
    case 0xa100: return it.kind == K::Tool && (it.tool == "wall" || it.tool == "room"); // Wall Tool, Room Tool
    case 0xa300: { // Doors & Windows; gates are with Miscellaneous
        const uint16_t bits = sub == 0xb320 ? 0x01 : sub == 0xb330 ? 0x02 : sub == 0xb340 ? 0x04 : sub == 0xb350 ? 0x10 : 0x17;
        return object(build_type::Openings, bits);
    }
    case 0xa400:
    case 0xa500: {
        if (it.kind != (category == 0xa400 ? K::Floor : K::Wall)) return false;
        const std::string_view want = covering_subsort_of(sub);
        return want.empty() || it.subsort == want;
    }
    case 0xa600: return (sub == 0 || sub == 0xb630) && object(build_type::General, 0x20);
    case 0xa900:
        if (sub == 0xb920) return it.kind == K::Tool && it.tool.starts_with("roof:");
        if (sub == 0xb930) return it.kind == K::Roof;
        if (sub == 0) return (it.kind == K::Tool && it.tool.starts_with("roof:")) || it.kind == K::Roof;
        return false;
    case 0xa200: return it.kind == K::Tool && (it.tool == "foundation" || it.tool == "deck" || it.tool == "pool");
    case 0xa700:
        if (it.kind == K::TerrainPaint) return sub == 0 || sub == 0xb730;
        if (it.kind == K::Tool && it.tool == "water") return sub == 0 || sub == 0xb740;
        return (sub == 0 || sub == 0xb720) && it.kind == K::Tool && (it.tool == "raise" || it.tool == "lower" || it.tool == "level" || it.tool == "smooth");
    case 0xa800: {
        const uint16_t bits = sub == 0xb820 ? 0x01 : sub == 0xb830 ? 0x02 : sub == 0xb840 ? 0x04 : 0x07;
        return object(build_type::Garden, bits);
    }
    case 0xaa00:
        switch (sub) {
        case 0xba20: return object(build_type::General, 0x08);
        case 0xba30: return fireplace;
        case 0xba40: return object(build_type::General, 0x40);
        case 0xba50: return it.kind == K::Fence;
        case 0xba60: return object(build_type::Openings, 0x08);
        case 0: return object(build_type::General, 0x48) || object(build_type::Openings, 0x08) || fireplace || it.kind == K::Fence;
        default: return false;
        }
    default: return false;
    }
}

// Which motive each Needs bar shows, by its caption: the game's motive numbers.
int motive_of(std::string_view caption)
{
    if (caption == "Hunger") return 7;
    if (caption == "Comfort") return 6;
    if (caption == "Bladder") return 9;
    if (caption == "Energy") return 5;
    if (caption == "Fun") return 15;
    if (caption == "Social") return 14;
    if (caption == "Hygiene") return 8;
    if (caption == "Environment") return 13;
    return -1;
}

} // namespace

LiveHud::LiveHud(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
    uint8_t language)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_font(font)
    , m_styles(styles)
    , m_language(language)
{
}

namespace {

// A bar (a GZWinGen with its fill, id 3, among its own images) filled to `fraction`.
void fill_bar(ui::View& view, ui::Element* bar, float fraction, bool vertical = false)
{
    if (!bar) return;
    for (auto& c : bar->children) {
        if (c->id == 3) view.set_fill(c.get(), 0, std::clamp(fraction, 0.0f, 1.0f), vertical);
    }
}

std::string hour_text(int hour)
{
    hour = ((hour % 24) + 24) % 24;
    const int h12 = hour % 12 == 0 ? 12 : hour % 12;
    return std::format("{} {}", h12, hour < 12 ? "AM" : "PM");
}

} // namespace

bool LiveHud::load(std::string& error)
{
    auto make = [&](uint32_t instance, std::unique_ptr<ui::View>& view) {
        view = std::make_unique<ui::View>(m_renderer, m_resources);
        view->set_font(m_font, m_styles);
        view->set_sound_handler(m_sound);
        view->set_language(m_language);
        return view->load(ResourceKey{type_ids::UIScript, kUiGroup, instance, 0}, error);
    };
    if (!make(kPuck, m_puck) || !make(kSimPanel, m_panel) || !make(kNeedsPanel, m_needs) || !make(kWantsPanel, m_wants)) return false;
    // The other tabs' panels; a missing one leaves its tab doing nothing.
    for (auto [instance, view] : {std::pair{kRelationsPanel, &m_relations}, std::pair{kCareerPanel, &m_career},
             std::pair{kSimologyPanel, &m_simology}, std::pair{kRewardsPanel, &m_rewards}}) {
        if (!make(instance, *view)) {
            log::warn("Live mode panel {:08X} unavailable: {}", instance, error);
            view->reset();
            error.clear();
        }
    }
    // Simology: the personality side, with interests folded away; one background.
    if (m_simology) {
        show(m_simology->find(0x20000000), false);
        show(m_simology->find(0x0000a002), false);
        for (uint32_t bar = 0x1001; bar <= 0x1005; ++bar) {
            // Each personality bar's second fill (its zodiac's own points) isn't used.
            if (ui::Element* b = m_simology->find(bar)) {
                for (auto& c : b->children) {
                    if (c->id == 0xaa) show(c.get(), false);
                }
            }
        }
    }
    // The personality labels hug their bars: the left ones end at it, the right ones start after it.
    if (m_simology) {
        if (ui::Element* sub = m_simology->find(0x10000000)) {
            for (auto& c : sub->children) {
                if (c->clsid == "0x4ca92f03") c->set("align", c->area.x < 200 ? "right" : "left");
            }
        }
    }
    // Skills & Career: the collapsed background; each skill bar's
    // requirement marker shows only with a promotion in sight.
    if (m_career) {
        show(m_career->find(0x8cb609ab), false);
        if (ui::Element* skills = m_career->find_caption("Skills")) {
            for (auto& c : skills->children) {
                for (auto& part : c->children) {
                    if (part->id == 5) show(part.get(), false);
                }
            }
        }
    }
    // Rewards: the aspiration rewards, the career's tucked away.
    if (m_rewards) {
        show(m_rewards->find(0x20000000), false);
        show(m_rewards->find(0x40000000), true);
        show(m_rewards->find(0x50000000), false);
        show(m_rewards->find(0x60000000), false);
        // The Sim's inventory first; its message where the catalog shows rewards.
        m_rewards->set_custom_draw([this](const ui::Element& e, float x, float y, float w, float h) {
            if (e.id != 0x40000000 || m_rewards_view != RewardsView::Inventory || !m_font) return;
            // The game's panel body text, wrapped well inside the catalog's frame.
            draw_wrapped(kEmptyInventory, x + 185, y + 20, w - 225, h - 40, m_styles->size("PanelCatalogBodyText", 13.0f),
                {5, 6, 113, 255}, true, m_styles->font("PanelCatalogBodyText"));
        });
        show(m_rewards->find(0xa0000000), false);
        show(m_rewards->find(0xd0000000), false);
    }
    for (auto [instance, view] : {std::pair{kOptionsPanel, &m_options}, std::pair{kBuyPanel, &m_buy}, std::pair{kBuildPanel, &m_build}}) {
        if (!make(instance, *view)) {
            log::warn("Panel {:08X} unavailable: {}", instance, error);
            view->reset();
            error.clear();
        }
    }
    if (m_options) {
        // No tutorial to leave; saving isn't something this does yet; Back
        // shows only with an options page open.
        show(m_options->find(0x0000a211), false);
        show(m_options->find(0x0000a250), false);
        if (ui::Element* save = m_options->find(0x0000a230)) save->set("winflag_enabled", "no");
    }
    // Build: the top level of its categories.
    if (m_build) {
        if (ui::Element* sorts = m_build->find(0x000000a8)) {
            for (auto& c : sorts->children) show(c.get(), c->id == 0x0000a000);
        }
        open_sort(*m_build, 0xb010);
        show(m_build->find(0x000000b2), false);
        show(m_build->find(0x000000b3), false);
        // The catalog collapsed; the auto roof choices only with Roofing open.
        if (ui::Element* catalog = m_build->find(0xad502bbf)) show(catalog->find(0x00002000), false);
        show(m_build->find(0x000000ac), false);
        if (ui::Element* catalog = m_build->find(0xad502bbf)) {
            for (uint32_t holder : {0x0000100au, 0x0000200au}) show(catalog->find(holder), false);
        }
        m_build->set_custom_draw([this](const ui::Element& e, float x, float y, float, float) {
            if ((e.id == 0x00001008 || e.id == 0x00002008) && e.parent) draw_catalog(*e.parent, x - e.area.x, y - e.area.y);
        });
    }
    // Buy: by function, its top level, with the catalog collapsed.
    if (m_buy) {
        show(m_buy->find(0x4cc48aa1), true);
        show(m_buy->find(0x4cc48aa2), false);
        show(m_buy->find(0x4cc48aa3), false);
        if (ui::Element* sorts = m_buy->find(0x00000a00)) {
            show(sorts, true);
            for (auto& c : sorts->children) show(c.get(), c->id == 0x0000a000);
        }
        if (ui::Element* catalog = m_buy->find(0x898f42cd)) {
            show(catalog->find(0x00002000), false);
            // Removing from a collection: there are no collections yet.
            for (uint32_t holder : {0x0000100au, 0x0000200au}) show(catalog->find(holder), false);
        }
        m_buy->set_custom_draw([this](const ui::Element& e, float x, float y, float, float) {
            // Over the catalog's background: after its last part, the scroll bar.
            if ((e.id == 0x00001008 || e.id == 0x00002008) && e.parent) draw_catalog(*e.parent, x - e.area.x, y - e.area.y);
        });
        set_buy_sort(false);
    }
    // The catalog's need ratings ("Comfort: %d") and skills ("+ Cooking").
    {
        std::string e;
        if (auto data = m_resources.read(ResourceKey{type_ids::TextList, 0xFFFFFFFF, 0xa0, 0}, e)) {
            if (auto t = StringTable::parse(*data, e)) {
                for (size_t i = 0; i < t->count(1); ++i) m_rating_names.push_back(t->get(i, m_language).value_or(""));
            }
        }
    }
    if (m_relations) {
        show(m_relations->find(0x00002000), false);
        // The collapsed panel's background as the layout has it: the left end
        // with its tab (0x10A1), the middle and the rounded right end (0x1003).
        show(m_relations->find(0x00001001), false);
        show(m_relations->find(0x000010a3), false);
        show(m_relations->find(0x00001003), true);
    }

    // The puck: the walls flyout opens on demand only.
    show_wall_display();

    // The Sim panel: the collapsed state, without the Wants and Fears panel.
    for (const char* hidden : {"Front Cap - Expanded", "End Cap - Expanded - No SubPanel", "End Cap - Expanded - SubPanel",
             "SubPanel Background - Tile", "Mood SubPanel - expanded", "Button Holder - Expanded"}) {
        show(m_panel->find_caption(hidden), false);
    }
    // With the Wants and Fears panel open beside the portrait, its overlay
    // joins them and the rest of the panel moves right.
    show(m_panel->find_caption("WF panel open overlay"), true);
    for (const char* moved : {"Mood SubPanel - collapsed", "ButtonHolder - minimized", "End Cap - Collapsed - No SubPanel",
             "End Cap - Collapsed - SubPanel"}) {
        if (ui::Element* e = m_panel->find_caption(moved)) m_after_wants.emplace_back(e, e->area.x);
    }
    m_panel->set_custom_draw([this](const ui::Element& e, float x, float y, float w, float h) { draw_meter(e, x, y, w, h); });
    m_needs->set_custom_draw([this](const ui::Element& e, float x, float y, float w, float h) { draw_meter(e, x, y, w, h); });
    // The wants and fears in their panel.
    m_wants_panel = std::make_unique<WantsPanel>(m_renderer, m_resources, m_font, m_styles, m_language);
    m_wants_panel->set_sound_handler(m_sound);
    m_wants_panel->set_loop_handlers(m_loop_start, m_loop_stop);
    m_wants_panel->set_sim_lookup([this](const std::filesystem::path& character) { return sim_name(character); },
        [this](const std::filesystem::path& character, int& w, int& h, std::vector<uint8_t>& rgba) {
            const Portrait* p = portrait(character);
            if (!p || p->rgba.empty()) return false;
            w = p->width;
            h = p->height;
            rgba = p->rgba;
            return true;
        });
    // Wants about an object with no icon of their own show the object.
    m_wants_panel->set_model_picture([this](const std::string& model, int size, std::vector<uint8_t>& rgba) {
        if (!m_thumbnailer) return false;
        BuyItem item;
        item.kind = BuyItem::Kind::Object;
        item.model = model;
        return m_thumbnailer(item, size, rgba);
    });
    if (std::string wants_error; !m_wants_panel->load(wants_error)) {
        log::warn("Wants and Fears panel unavailable: {}", wants_error);
        m_wants_panel.reset();
    }
    // The family tree popup; without it the Family Tree button does nothing.
    m_family_tree = std::make_unique<FamilyTreePopup>(m_renderer, m_resources, m_font, m_styles, m_language);
    m_family_tree->set_sound_handler(m_sound);
    m_family_tree->set_lookups([this](const std::filesystem::path& character) { return sim_name(character); },
        [this](const std::filesystem::path& character, int& w, int& h, std::vector<uint8_t>& rgba) {
            const Portrait* p = portrait(character);
            if (!p || p->rgba.empty()) return false;
            w = p->width;
            h = p->height;
            rgba = p->rgba;
            return true;
        });
    if (std::string tree_error; !m_family_tree->load(tree_error)) {
        log::warn("Family tree unavailable: {}", tree_error);
        m_family_tree.reset();
    }
    m_question = std::make_unique<QuestionDialog>(m_renderer, m_resources, m_font, m_styles, m_language);
    m_question->set_sound_handler(m_sound);
    // The food dialog; without it shops sell what fills the fridge.
    m_food_dialog = std::make_unique<FoodDialog>(m_renderer, m_resources, m_font, m_styles, m_language);
    m_food_dialog->set_sound_handler(m_sound);
    if (std::string food_error; !m_food_dialog->load(food_error)) {
        log::warn("Buy Food dialog unavailable: {}", food_error);
        m_food_dialog.reset();
    }
    // The notification tray; without it notices are dropped.
    m_notifications = std::make_unique<NotificationTray>(m_renderer, m_resources, m_font, m_styles, m_language);
    m_notifications->set_sound_handler(m_sound);
    if (std::string tray_error; !m_notifications->load(tray_error)) {
        log::warn("Notifications unavailable: {}", tray_error);
        m_notifications.reset();
    }
    m_loaded = true;
    log::info("Live mode panels: puck {}, Sim panel {}, Needs {} elements", m_puck->stats().elements, m_panel->stats().elements,
        m_needs->stats().elements);
    return true;
}

const Portrait* LiveHud::portrait(const std::filesystem::path& character)
{
    if (auto it = m_portraits.find(character); it != m_portraits.end()) return it->second.get();
    std::shared_ptr<Portrait> out;
    std::string error;
    auto package = character.empty() ? std::nullopt : DbpfPackage::open(character, error);
    for (const auto& e : package ? package->entries() : std::vector<DbpfEntry>{}) {
        if (e.key.type != type_ids::Image) continue;
        auto data = package->read(e, error);
        auto img = data ? decode_image(*data, error) : std::nullopt;
        if (!img) continue;
        // A character file holds its portraits as images; the first with
        // anything drawn is the head shot.
        size_t drawn = 0;
        for (size_t i = 0; i + 3 < img->rgba.size(); i += 4) drawn += std::max({img->rgba[i], img->rgba[i + 1], img->rgba[i + 2]}) > 16 ? 1 : 0;
        if (drawn < img->rgba.size() / 4 / 40) continue;
        // The head shot is a photo on black: the black reaching in from the
        // edges becomes see-through, as the game shows it.
        const int w = img->width, h = img->height;
        std::vector<uint8_t> seen(static_cast<size_t>(w) * h, 0);
        std::vector<int> stack;
        auto dark = [&](int i) {
            const uint8_t* p = &img->rgba[static_cast<size_t>(i) * 4];
            return std::max({p[0], p[1], p[2]}) < 14;
        };
        for (int x = 0; x < w; ++x) stack.insert(stack.end(), {x, (h - 1) * w + x});
        for (int y = 0; y < h; ++y) stack.insert(stack.end(), {y * w, y * w + w - 1});
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            if (seen[static_cast<size_t>(i)] || !dark(i)) continue;
            seen[static_cast<size_t>(i)] = 1;
            img->rgba[static_cast<size_t>(i) * 4 + 3] = 0;
            const int x = i % w, y = i / w;
            if (x > 0) stack.push_back(i - 1);
            if (x + 1 < w) stack.push_back(i + 1);
            if (y > 0) stack.push_back(i - w);
            if (y + 1 < h) stack.push_back(i + w);
        }
        out = std::make_shared<Portrait>(Portrait{w, h, std::move(img->rgba)});
        break;
    }
    m_portraits[character] = out;
    return out.get();
}

void LiveHud::set_portrait(const std::filesystem::path& character)
{
    if (m_portrait_set && character == m_portrait_for) return;
    m_portrait_for = character;
    m_portrait_set = true;
    ui::Element* thumb = m_panel->find_caption("sim thumb");
    if (!thumb) return;
    if (const Portrait* p = portrait(character)) m_panel->set_element_image(thumb, p->width, p->height, p->rgba);
    else m_panel->set_element_image(thumb, 1, 1, std::vector<uint8_t>(4, 0));
}

void LiveHud::notice(const NeighborhoodView::NoticeEvent& event)
{
    if (!m_notifications) return;
    using Kind = NeighborhoodView::NoticeEvent::Kind;
    switch (event.kind) {
    case Kind::Show: {
        Notice n = event.notice;
        if (!n.portrait && !n.character.empty()) {
            if (const Portrait* p = portrait(n.character); p && !p->rgba.empty()) {
                n.portrait = std::make_shared<const std::vector<uint8_t>>(p->rgba);
                n.portrait_width = p->width;
                n.portrait_height = p->height;
            }
        }
        m_notifications->push(std::move(n));
        break;
    }
    case Kind::Modify: m_notifications->set_script_text(event.notice.script_id, event.notice.text, false); break;
    case Kind::Append: m_notifications->set_script_text(event.notice.script_id, event.notice.text, true); break;
    case Kind::Stop: m_notifications->close_script(event.notice.script_id); break;
    }
}

void LiveHud::update(const NeighborhoodView::HudInfo& info)
{
    if (!m_loaded) return;
    m_info = info;
    if (m_wants_panel) m_wants_panel->update(info.wants, info.wants_owner, info.female);
    // A new Sim has no character file to read a portrait from: its head
    // shot comes with it, under the name that stands for it.
    auto seed = [&](const std::filesystem::path& key, const std::shared_ptr<const std::vector<uint8_t>>& image) {
        if (!image || image->size() != 64 * 64 * 4 || m_portraits.contains(key)) return;
        m_portraits[key] = std::make_shared<Portrait>(Portrait{64, 64, *image});
    };
    seed(info.character, info.portrait);
    for (const auto& f : info.family) seed(f.character, f.portrait);

    // Buy mode: the catalog page's pictures (a few a frame, drawn before
    // the panel), and the description of the object under the mouse.
    m_thumbs_this_frame = 0;
    if (m_mode != Mode::Live && !m_options_open) {
        const size_t first = static_cast<size_t>(m_catalog_page) * catalog_page_size();
        for (size_t k = first; k < first + catalog_page_size() && k < m_catalog_shown.size(); ++k) thumbnail(m_catalog[m_catalog_shown[k]]);
        show_product(m_catalog_hover);
    } else {
        show_product(std::nullopt);
    }
    update_queue();

    if (ui::Element* funds = m_puck->find(0x00003000)) m_puck->set_text(funds, info.funds ? money(*info.funds) : "");
    show_wall_display();
    // The mode's button stays down, and Options' while it's open.
    m_puck->set_latched(m_puck->find(kLiveButton), m_mode == Mode::Live && !m_options_open);
    m_puck->set_latched(m_puck->find(kBuyButton), m_mode == Mode::Buy && !m_options_open);
    m_puck->set_latched(m_puck->find(kBuildButton), m_mode == Mode::Build && !m_options_open);
    m_puck->set_latched(m_puck->find(kOptionsButton), m_options_open);

    // Clock and speeds: the current speed's button stays down.
    if (ui::Element* clock = m_panel->find_caption("Mon 10:30 am")) m_panel->set_text(clock, info.clock);
    ui::Element* root = m_panel->root();
    const char* speeds[] = {"Pause - P", "Normal Speed - 1", "High Speed - 2", "Ultra Speed - 3"};
    for (int i = 0; i < 4; ++i) {
        if (ui::Element* b = root ? find_tip(*root, speeds[i]) : nullptr) m_panel->set_latched(b, info.speed == i);
    }

    // The picked Sim: portrait, life stage, aspiration.
    set_portrait(info.sim ? info.character : std::filesystem::path{});
    ui::Element* ages = m_panel->find_caption("Ages Container");
    const std::pair<const char*, char> stages[] = {
        {"Ages - toddler", 'p'}, {"Ages - child", 'c'}, {"Ages - teen", 't'}, {"Ages - adult", 'a'}, {"Ages - elder", 'e'}};
    for (const auto& [caption, age] : stages) show(child_caption(ages, caption), info.sim && info.age == age);
    // The game's aspiration flags: romance 1, family 2, fortune 4,
    // popularity 16, knowledge 32, grow up 64.
    ui::Element* aspirations = m_panel->find_caption("Aspirations");
    const std::pair<const char*, int> kinds[] = {{"Romance Aspiration", 1}, {"Family Aspiration", 2}, {"Fortune Aspiration", 4},
        {"Popularity Aspiration", 16}, {"Knowledge Aspiration", 32}, {"Grow Up Aspiration", 64}};
    for (const auto& [caption, flag] : kinds) show(child_caption(aspirations, caption), info.sim && (info.aspiration & flag) != 0);

    // The Needs panel's motive set for the Sim's age.
    show(m_needs->find_caption("Toddler Motives"), info.age == 'p');
    show(m_needs->find_caption("Child Motives"), info.age == 'c');
    show(m_needs->find_caption("TeenAdult/Elder Motives"), info.age != 'p' && info.age != 'c');
    if (!info.sim) m_tab = Tab::None;
    // The mood meter turns platinum only at the top of the aspiration meter
    // (score -1000..1000 as six steps, as the Rewards panel shows it).
    {
        const int score = info.person_data.size() > 160 ? info.person_data[160] : 0;
        const bool platinum = info.sim && (score + 1000) * 6 / 2001 >= 5;
        for (uint32_t id : {0x49064805u, 0x49064806u, 0x49064807u, 0x49064808u, 0x4bdeffa2u}) show(m_panel->find(id), platinum);
    }

    // The household's portraits: green behind a Sim in a good mood, red in a bad one.
    bool rebuilt = m_family.size() != info.family.size();
    for (size_t i = 0; i < info.family.size() && !rebuilt; ++i) rebuilt = m_family[i].character != info.family[i].character;
    if (rebuilt) {
        m_family.clear();
        for (const auto& f : info.family) {
            Member m;
            m.view = std::make_unique<ui::View>(m_renderer, m_resources);
            m.view->set_sound_handler(m_sound);
            std::string error;
            if (!m.view->load(ResourceKey{type_ids::UIScript, kUiGroup, kFamilyMember, 0}, error)) {
                log::warn("Family portrait unavailable: {}", error);
                m_family.clear();
                break;
            }
            m.character = f.character;
            if (const Portrait* p = portrait(f.character)) {
                if (ui::Element* t = m.view->find_caption("thumbnail")) m.view->set_element_image(t, p->width, p->height, p->rgba);
            }
            m_family.push_back(std::move(m));
        }
    }
    for (size_t i = 0; i < m_family.size() && i < info.family.size(); ++i) {
        Member& m = m_family[i];
        m.walker = info.family[i].walker;
        show(m.view->find_caption("green bg"), info.family[i].mood >= 0);
        show(m.view->find_caption("red bg"), info.family[i].mood < 0);
        if (ui::Element* root = m.view->root()) {
            for (auto& c : root->children) {
                if (c->clsid == "GZWinBtn") m.view->set_latched(c.get(), info.family[i].selected);
            }
        }
    }
    // The open tab's button stays down.
    const std::pair<const char*, Tab> tabs[] = {{"needs", Tab::Needs}, {"relationship", Tab::Relationships}, {"job", Tab::Career},
        {"simology", Tab::Simology}, {"rewards", Tab::Rewards}};
    for (const auto& [caption, tab] : tabs) {
        if (ui::Element* holder = m_panel->find_caption("ButtonHolder - minimized")) {
            m_panel->set_latched(child_caption(holder, caption), m_tab == tab);
        }
    }
    switch (m_tab) {
    case Tab::Simology: fill_simology(); break;
    case Tab::Career: fill_career(); break;
    case Tab::Rewards: fill_rewards(); break;
    case Tab::Relationships: fill_relations(); break;
    default: break;
    }
}

ui::View* LiveHud::tab_view(Tab tab) const
{
    switch (tab) {
    case Tab::Needs: return m_needs.get();
    case Tab::Relationships: return m_relations.get();
    case Tab::Career: return m_career.get();
    case Tab::Simology: return m_simology.get();
    case Tab::Rewards: return m_rewards.get();
    default: return nullptr;
    }
}

const std::string& LiveHud::sim_name(const std::filesystem::path& character)
{
    auto it = m_names.find(character);
    if (it == m_names.end()) {
        std::string name;
        if (auto card = load_sim_card(character, m_language)) name = card->first_name + " " + card->last_name;
        it = m_names.emplace(character, std::move(name)).first;
    }
    return it->second;
}

void LiveHud::fill_simology()
{
    if (!m_simology) return;
    const auto& pd = m_info.person_data;
    auto value = [&](size_t i) { return i < pd.size() ? pd[i] : 0; };
    // Personality: 0 to 1000 in the person data, ten points on each bar.
    const std::pair<uint32_t, size_t> traits[] = {{0x1001, 7}, {0x1003, 6}, {0x1005, 3}, {0x1004, 5}, {0x1002, 2}};
    for (const auto& [bar, index] : traits) fill_bar(*m_simology, m_simology->find(bar), value(index) / 1000.0f);
    // The zodiac sign (1 Aries .. 12 Pisces), as Create a Sim draws it.
    static constexpr uint32_t kZodiac[] = {0xca200451, 0xca200416, 0xca200466, 0xca200436, 0xca200446, 0xca200442,
        0xca200457, 0xca200431, 0xca200462, 0xca200427, 0xca200412, 0xca200421};
    if (ui::Element* z = m_simology->find(0x1006)) {
        const int sign = value(70);
        if (sign >= 1 && sign <= 12) z->set("image", std::format("{{499db772,{:08x}}}", kZodiac[sign - 1]));
        show(z, sign >= 1 && sign <= 12);
    }
    // Fitness: the fuller the bar, the trimmer the Sim (fatness 0 to 1000).
    const float fat = std::clamp(value(82) / 1000.0f, 0.0f, 1.0f);
    fill_bar(*m_simology, m_simology->find(0x1008), 1.0f - fat, true);
    show(m_simology->find(0x1009), fat < 0.34f);
    show(m_simology->find(0x100a), fat >= 0.34f && fat < 0.67f);
    show(m_simology->find(0x100b), fat >= 0.67f);
}

void LiveHud::fill_career()
{
    if (!m_career) return;
    const auto& pd = m_info.person_data;
    auto value = [&](size_t i) { return i < pd.size() ? pd[i] : 0; };
    // The state for the Sim's age and job.
    const bool job = m_info.job.has_value() && !m_info.job->title.empty();
    const char age = m_info.age;
    show(m_career->find(0x000000a1), age == 'p');
    show(m_career->find(0x000000a2), age == 'c');
    show(m_career->find(0x000000a3), age == 't');
    show(m_career->find(0x000000a4), age == 'a' && job);
    show(m_career->find(0x000000a5), age == 'a' && !job);
    show(m_career->find(0x000000a9), age == 'e');
    if (ui::Element* teen = m_career->find(0x000000a3)) {
        show(teen->find(0x000000b1), !job);
        show(teen->find(0x000000b2), false);
        show(teen->find(0x000000b3), job);
    }
    if (ui::Element* elder = m_career->find(0x000000a9)) {
        show(elder->find(0x000000c1), !job);
        show(elder->find(0x000000c2), false);
        show(elder->find(0x000000c3), job);
    }
    // The job's title, pay, hours and days, wherever this state shows them.
    ui::Element* state = nullptr;
    if (age == 'a') state = m_career->find(job ? 0x000000a4 : 0x000000a5);
    else if (age == 't') state = m_career->find(0x000000a3);
    else if (age == 'e') state = m_career->find(0x000000a9);
    else if (age == 'c') state = m_career->find(0x000000a2);
    std::function<void(ui::Element&)> each = [&](ui::Element& e) {
        if (!e.get_bool("winflag_visible", true)) return;
        if (job) {
            const auto& j = *m_info.job;
            if (e.id == 0x77e74b47) m_career->set_text(&e, j.title);
            else if (e.id == 0x47e74b6d) m_career->set_text(&e, money(j.salary));
            else if (e.id == 0x27e74b64) m_career->set_text(&e, std::format("{} - {}", hour_text(j.start_hour), hour_text(j.start_hour + j.hours)));
        }
        // The work (or school) days: lit when working, dark when off; the
        // marker under today.
        if (e.id == 0x47e74b6e) {
            const int days = job ? m_info.job->work_days : 0x3E; // school: Monday to Friday
            static constexpr const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
            int today = -1;
            for (int d = 0; d < 7; ++d) {
                if (m_info.clock.starts_with(kDays[d])) today = d;
            }
            for (auto& c : e.children) {
                if (c->id >= 0x0c1fc411 && c->id <= 0x0c1fc417) {
                    c->set("winflag_enabled", (days >> (c->id - 0x0c1fc411) & 1) ? "yes" : "no");
                } else if (c->id == 0x0c1fc421) {
                    show(c.get(), today >= 0);
                    c->area.x = 4.0f + 16.0f * static_cast<float>(std::max(today, 0));
                }
            }
        }
        // How long a Sim has off isn't known here.
        if (e.id == 0xec2cfcfd) show(&e, false);
        if (e.id == 0xec2d3bba) {
            // The report card: school performance (-100 to 100) as A+ to F.
            static constexpr const char* kGrades[] = {"A+", "A", "A-", "B+", "B", "B-", "C+", "C", "C-", "D+", "D", "D-", "F"};
            const int v = std::clamp<int>(value(56), -100, 100);
            m_career->set_text(&e, kGrades[std::clamp((100 - v) * 13 / 201, 0, 12)]);
        }
        for (auto& c : e.children) each(*c);
    };
    if (state) each(*state);
    // Performance: the job's, or school's for the young.
    ui::Element* perf = m_career->find(0x000000a7);
    show(perf, job || age == 'c' || age == 't');
    if (perf) {
        const int v = std::clamp<int>(job ? value(63) : value(56), -100, 100);
        fill_bar(*m_career, perf, (v + 100) / 200.0f, true);
        for (auto& c : perf->children) {
            if (c->id == 4) show(c.get(), false);
        }
    }
    show(m_career->find(0x000000a8), false);
    // Skills: 0 to 1000, ten points on each bar, in the panel's order.
    const size_t skills[] = {10, 12, 11, 17, 18, 15, 9};
    for (uint32_t i = 0; i < 7; ++i) {
        const bool grown = age != 'p';
        ui::Element* bar = m_career->find(0x4bdeff01 + i);
        fill_bar(*m_career, bar, grown ? value(skills[i]) / 1000.0f : 0);
    }
    show(m_career->find_caption("Skills"), age != 'p');
}

void LiveHud::draw_wrapped(std::string_view text, float x, float y, float w, float h, float size, ui::Color color, bool centered,
    ui::Font* font)
{
    if (!font) font = m_font;
    if (!font) return;
    // Words to lines that fit `w`, the block centred in the box.
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(' ', at);
        if (end == std::string_view::npos) end = text.size();
        const std::string word(text.substr(at, end - at));
        const std::string tried = line.empty() ? word : line + " " + word;
        if (!line.empty() && font->measure(tried, size) > w) {
            lines.push_back(line);
            line = word;
        } else {
            line = tried;
        }
        at = end + 1;
    }
    if (!line.empty()) lines.push_back(line);
    // The game's styles are sized by cell height; its wrapped text adds a little leading.
    const float lh = std::max(font->line_height(size), std::round(size * 1.15f));
    float ly = centered ? y + std::max(0.0f, (h - lh * static_cast<float>(lines.size())) / 2) : y;
    for (const std::string& l : lines) {
        if (!centered && ly + lh > y + h + 1) break;
        font->draw(l, std::floor(centered ? x + (w - font->measure(l, size)) / 2 : x), std::floor(ly), size, color);
        ly += lh;
    }
}

void LiveHud::fill_rewards()
{
    if (!m_rewards) return;
    // Which page shows: the inventory, the aspiration rewards or the career's.
    show(m_rewards->find(0x60000000), m_rewards_view == RewardsView::Aspiration);
    show(m_rewards->find(0x50000000), m_rewards_view == RewardsView::Career);
    show(m_rewards->find(0x20000000), m_rewards_view == RewardsView::Career);
    show(m_rewards->find(0x40000000), m_rewards_view != RewardsView::Career);
    show(m_rewards->find(0xa0000000), m_rewards_view == RewardsView::Career);
    show(m_rewards->find(0xb0000000), m_rewards_view != RewardsView::Career);
    const auto& pd = m_info.person_data;
    auto value = [&](size_t i) { return i < pd.size() ? pd[i] : 0; };
    // Reward points: earned less spent, kept in tens.
    if (ui::Element* points = m_rewards->find(0x000000a1)) {
        std::string digits = std::to_string(std::max(0, (value(162) - value(161)) * 10));
        std::string out;
        for (size_t i = 0; i < digits.size(); ++i) {
            if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
            out += digits[i];
        }
        m_rewards->set_text(points, out);
    }
    // The aspiration button shows the Sim's aspiration level (score -1000..1000 as six steps).
    if (ui::Element* open = m_rewards->find(0xc0000000)) {
        const int score = value(160);
        const int level = std::clamp((score + 1000) * 6 / 2001, 0, 5);
        for (auto& c : open->children) show(c.get(), c->id == static_cast<uint32_t>(level + 1));
    }
}

void LiveHud::fill_relations()
{
    if (!m_relations) return;
    // Who's listed, by the filter buttons.
    std::vector<size_t> shown;
    for (size_t i = 0; i < m_info.relations.size(); ++i) {
        const auto& r = m_info.relations[i];
        const bool friends = (r.flags & 0x30) != 0;
        if ((r.flags & 0x8000) == 0 && r.lifetime == 0 && r.daily == 0) continue; // never met
        if (m_relation_filter == Filter::Friends && !friends) continue;
        if (m_relation_filter == Filter::Household && !r.household) continue;
        // Family: anyone related to them (parents, children, brothers and
        // sisters, spouse, ...), living with them or not.
        if (m_relation_filter == Filter::Family && r.family == 0 && !r.household) continue;
        shown.push_back(i);
    }
    const int pages = std::max<int>(1, static_cast<int>((shown.size() + kRelationColumns - 1) / kRelationColumns));
    m_relation_page = std::clamp(m_relation_page, 0, pages - 1);
    const size_t first = static_cast<size_t>(m_relation_page) * kRelationColumns;
    std::vector<size_t> page(shown.begin() + static_cast<std::ptrdiff_t>(std::min(first, shown.size())),
        shown.begin() + static_cast<std::ptrdiff_t>(std::min(first + kRelationColumns, shown.size())));
    if (ui::Element* collapsed = m_relations->find(0x00001000)) {
        if (ui::Element* prev = collapsed->find(0x00001004)) prev->set("winflag_enabled", m_relation_page > 0 ? "yes" : "no");
        if (ui::Element* next = collapsed->find(0x00001005)) next->set("winflag_enabled", m_relation_page + 1 < pages ? "yes" : "no");
        const std::pair<uint32_t, Filter> filters[] = {{0x0ba16779, Filter::Family}, {0x0ba16778, Filter::Friends},
            {0x0ba16776, Filter::Household}, {0x0ba16777, Filter::All}};
        for (const auto& [id, f] : filters) m_relations->set_latched(collapsed->find(id), m_relation_filter == f);
    }
    if (page == m_cell_relation && m_relation_cells.size() == page.size()) {
        // Same Sims: only the bars move.
    } else {
        m_relation_cells.clear();
        for (size_t i = 0; i < page.size(); ++i) {
            auto cell = std::make_unique<ui::View>(m_renderer, m_resources);
            cell->set_font(m_font, m_styles);
            cell->set_language(m_language);
            cell->set_sound_handler(m_sound);
            std::string error;
            if (!cell->load(ResourceKey{type_ids::UIScript, kUiGroup, kRelationCell, 0}, error)) {
                log::warn("Relationship cell unavailable: {}", error);
                break;
            }
            const auto& r = m_info.relations[page[i]];
            if (const Portrait* p = portrait(r.character)) {
                if (ui::Element* t = cell->find(0x000000a3)) cell->set_element_image(t, p->width, p->height, p->rgba);
            }
            // The frame button's tip names the Sim.
            if (ui::Element* frame = cell->find(0x000000a4)) frame->set("tiptext", sim_name(r.character));
            for (uint32_t icon : {0xa5u, 0xa6u, 0xa7u, 0xa8u, 0xabu}) show(cell->find(icon), false);
            // The bars: green to the right of the middle when good, red to the left when bad.
            const size_t relation = page[i];
            cell->set_custom_draw([this, relation](const ui::Element& e, float x, float y, float, float) {
                if (e.clsid != "GZWinGen" || (e.id != 0xa1 && e.id != 0xa2) || relation >= m_info.relations.size()) return;
                const auto& r = m_info.relations[relation];
                const int v = std::clamp(e.id == 0xa1 ? r.daily : r.lifetime, -100, 100);
                for (const auto& c : e.children) {
                    if (c->id != 3) continue;
                    const float mid = x + c->area.x + c->area.w / 2, len = c->area.w / 2 * static_cast<float>(std::abs(v)) / 100.0f;
                    const gfx::Color color = v >= 0 ? gfx::Color{110, 210, 60, 255} : gfx::Color{225, 60, 40, 255};
                    m_renderer->fill_rect({v >= 0 ? mid : mid - len, y + c->area.y, len, c->area.h}, color);
                }
            });
            for (uint32_t bar : {0xa1u, 0xa2u}) {
                if (ui::Element* b = cell->find(bar)) {
                    for (auto& c : b->children) {
                        if (c->id == 3 || c->id == 4) show(c.get(), false);
                    }
                }
            }
            m_relation_cells.push_back(std::move(cell));
        }
        m_cell_relation = page;
    }
    for (size_t i = 0; i < m_relation_cells.size() && i < page.size(); ++i) {
        ui::View& cell = *m_relation_cells[i];
        const auto& r = m_info.relations[page[i]];
        if (ui::Element* t = cell.find(0x000000a9)) cell.set_text(t, std::to_string(r.daily));
        if (ui::Element* t = cell.find(0x000000aa)) cell.set_text(t, std::to_string(r.lifetime));
    }
}

bool LiveHud::open_family_tree()
{
    if (!m_family_tree || !m_info.sim) return false;
    // The picked Sim in the neighbourhood's family trees; a Sim the trees
    // don't know (just moved in) stands alone.
    const FamilyGraph* graph = m_family_source ? m_family_source() : nullptr;
    std::optional<uint16_t> focus = graph ? graph->find(m_info.character) : std::nullopt;
    if (focus) {
        m_family_tree->open(*graph, *focus);
        return true;
    }
    FamilyGraph alone;
    alone.sims[0].character = m_info.character;
    m_family_tree->open(std::move(alone), 0);
    return true;
}

ui::View* LiveHud::side_panel() const
{
    if (m_options_open) return m_options.get();
    if (m_mode == Mode::Buy) return m_buy.get();
    if (m_mode == Mode::Build) return m_build.get();
    return nullptr;
}

void LiveHud::set_mode(Mode mode)
{
    if ((mode == Mode::Buy && !m_buy) || (mode == Mode::Build && !m_build)) return;
    m_mode = mode;
    m_options_open = false;
    // The catalog shows the mode's own objects.
    if (mode != Mode::Live) filter_catalog();
    m_catalog_hover.reset();
    m_catalog_picked.reset();
    m_option_page.reset();
    if (m_options) show(m_options->find(0x0000a250), false);
}

void LiveHud::toggle_options()
{
    if (!m_options) return;
    m_options_open = !m_options_open;
    m_option_page.reset();
    show(m_options->find(0x0000a250), false);
}

void LiveHud::open_sort(ui::View& view, uint32_t button)
{
    // The sorts sit side by side under one holder: the top level (0xa000) and
    // one per category, sharing its button's digit (0xa300 -> 0xb300). Back
    // (0xb?10) returns to the top level.
    ui::Element* holder = view.find(&view == m_buy.get() ? 0x00000a00 : 0x000000a8);
    if (!holder) return;
    const bool back = (button & 0xF0FF) == 0xb010;
    const uint32_t target = back ? 0x0000a000 : ((button & 0x0F00) | 0xb000);
    bool found = false;
    for (auto& c : holder->children) found = found || c->id == target;
    if (!found) return;
    for (auto& c : holder->children) show(c.get(), c->id == target);
    // A category's sort brings its own Back button where the panel's sort
    // buttons sit; they return with the top level.
    const bool top = target == 0x0000a000;
    if (&view == m_build.get()) {
        show(view.find(0x000000ac), target == 0x0000b900);
        show(view.find(0x000000a6), top);
        // Before a category is picked there's nothing to list: the catalog
        // opens with one, attached after the sort (fit_build_end).
        show(view.find(0xad502bbf), !top);
    } else {
        for (uint32_t id : {0x2c584e6cu, 0x4c578f23u, 0x2cace0cdu}) show(view.find(id), top);
    }
}

void LiveHud::set_buy_sort(bool by_room)
{
    if (!m_buy) return;
    m_buy_by_room = by_room;
    m_buy_function = 0;
    m_buy_subsort = 0xFFFF;
    m_buy_room = 0;
    if (ui::Element* rooms = m_buy->find(0x0000c000)) show(rooms, true);
    if (ui::Element* room = m_buy->find(0x0000d000)) show(room, false);
    filter_catalog();
    show(m_buy->find(0x4cc48aa1), !by_room);
    show(m_buy->find(0x4cc48aa2), by_room);
    show(m_buy->find(0x00000a00), !by_room);
    show(m_buy->find(0x00000c00), by_room);
    if (!by_room) open_sort(*m_buy, 0xb010);
    m_buy->set_latched(m_buy->find(0x2c584e6c), !by_room);
    m_buy->set_latched(m_buy->find(0x4c578f23), by_room);
}

void LiveHud::open_option_page(uint32_t button)
{
    // Each options button's page: graphics, audio, game, camera, credits.
    const uint32_t page = options_pages::page_for_button(button);
    if (!page) return;
    auto view = std::make_unique<ui::View>(m_renderer, m_resources);
    view->set_font(m_font, m_styles);
    view->set_language(m_language);
    view->set_sound_handler(m_sound);
    view->enable_scrollbars();
    std::string error;
    if (!view->load(ResourceKey{type_ids::UIScript, kUiGroup, page, 0}, error)) {
        log::warn("Options page unavailable: {}", error);
        return;
    }
    // The page's controls as the settings are.
    if (m_settings) options_pages::show(*view, page, *m_settings);
    m_option_page = std::move(view);
    m_option_page_id = page;
    show(m_options->find(0x0000a250), true);
}

void LiveHud::latch_brush(ui::View& view)
{
    for (uint32_t id = 0xb751; id <= 0xb753; ++id) {
        if (ui::Element* e = view.find(id)) view.set_latched(e, id == m_brush);
    }
}

bool LiveHud::handle_side_click(ui::View& view, const ui::Element& b)
{
    const std::string_view tip = b.get("tiptext").value_or("");
    if (&view == m_options.get()) {
        switch (b.id) {
        case 0x0000a210: set_mode(Mode::Live); m_action = Action::LeaveLot; return true;
        case 0x0000a220: set_mode(Mode::Live); m_action = Action::MainMenu; return true;
        case 0x0000a250: m_option_page.reset(); show(m_options->find(0x0000a250), false); return true;
        default: open_option_page(b.id); return true;
        }
    }
    if (&view == m_option_page.get()) {
        // The page's settings: changed ones are applied and saved.
        if (m_settings && options_pages::click(view, m_option_page_id, b, *m_settings) && m_settings_changed) m_settings_changed();
        return true;
    }
    // Buy and Build: categories open their sorts; tools aren't there yet.
    if (&view == m_buy.get() && (b.id == 0x2c584e6c || b.id == 0x4c578f23)) {
        set_buy_sort(b.id == 0x4c578f23);
        return true;
    }
    // Build mode's Undo and Redo.
    if (&view == m_build.get() && (b.id == 0x000000a1 || b.id == 0x000000a2)) {
        m_action = b.id == 0x000000a1 ? Action::Undo : Action::Redo;
        return true;
    }
    if (&view == m_buy.get() || &view == m_build.get()) {
        const uint32_t id = b.id;
        // The catalog's pages, and its bigger size.
        if (id == 0x00001004 || id == 0x00002004 || id == 0x00001005 || id == 0x00002005) {
            const int pages = std::max<int>(1, static_cast<int>((m_catalog_shown.size() + catalog_page_size() - 1) / catalog_page_size()));
            m_catalog_page = std::clamp(m_catalog_page + ((id & 0xF) == 5 ? 1 : -1), 0, pages - 1);
            return true;
        }
        if (id == 0x00001009 || id == 0x00002009) {
            m_catalog_expanded = id == 0x00001009;
            for (ui::View* v : {m_buy.get(), m_build.get()}) {
                ui::Element* catalog = v ? v->find(v == m_buy.get() ? 0x898f42cd : 0xad502bbf) : nullptr;
                if (!catalog) continue;
                show(catalog->find(0x00001000), !m_catalog_expanded);
                show(catalog->find(0x00002000), m_catalog_expanded);
            }
            m_catalog_page = 0;
            return true;
        }
    }
    if (&view == m_build.get()) {
        const uint32_t id = b.id;
        // The Terrain panel's brush sizes (small, medium, large).
        if (id >= 0xb751 && id <= 0xb753) {
            m_brush = id;
            latch_brush(view);
            using C = NeighborhoodView::HudCommand;
            m_side_command = id == 0xb751 ? C::BrushSmall : id == 0xb752 ? C::BrushMedium : C::BrushLarge;
            return true;
        }
        // A category: its sub-categories, and all of it in the catalog.
        if ((id & 0xF0FF) == 0xa000 && id != 0xa000 && id <= 0xaa00) {
            m_build_category = id;
            m_build_subsort = 0;
            open_sort(view, id);
            if (id == 0xa700) latch_brush(view);
            filter_catalog();
            return true;
        }
        if ((id & 0xF0FF) == 0xb010) {
            m_build_category = 0;
            open_sort(view, id);
            filter_catalog();
            return true;
        }
        if ((id & 0xF000) == 0xb000 && id <= 0xbfff && (id & 0xF) == 0 && m_build_category) {
            const std::string_view tip = b.get("tiptext").value_or("");
            m_build_subsort = tip == "All" ? 0 : id;
            if (b.parent) {
                for (auto& c : b.parent->children) view.set_latched(c.get(), c.get() == &b && m_build_subsort);
            }
            filter_catalog();
            // The tools among them (railings, fences, terrain) aren't there yet.
            if (m_catalog_shown.empty() && m_build_subsort) log::info("{} isn't available yet", tip);
            return true;
        }
    }
    if (&view == m_buy.get()) {
        const uint32_t id = b.id;
        // A category: its sub-categories, and all of it in the catalog.
        if ((id & 0xF0FF) == 0xa000 && id != 0xa000 && id <= 0xa900) {
            m_buy_function = static_cast<uint16_t>(1u << (((id >> 8) & 0xF) - 1));
            m_buy_subsort = 0xFFFF;
            open_sort(view, id);
            filter_catalog();
            return true;
        }
        if ((id & 0xF0FF) == 0xb010) {
            m_buy_function = 0;
            open_sort(view, id);
            filter_catalog();
            return true;
        }
        if ((id & 0xF000) == 0xb000 && id <= 0xbfff) {
            m_buy_subsort = buy_subsort_of(id);
            if (b.parent) {
                for (auto& c : b.parent->children) view.set_latched(c.get(), c.get() == &b && m_buy_subsort != 0xFFFF);
            }
            filter_catalog();
            return true;
        }
        // A room: what's sold for it, by function within it.
        if (const uint16_t room = buy_room_of(id)) {
            m_buy_room = room;
            m_buy_function = 0;
            show(view.find(0x0000c000), false);
            if (ui::Element* page = view.find(0x0000d000)) {
                show(page, true);
                for (auto& c : page->children) {
                    if ((c->id & 0xF000) == 0xe000) show(c.get(), (c->id & 0x0F00) == (id & 0x0F00));
                    if ((c->id & 0xF000) == 0xd000) view.set_latched(c.get(), false);
                }
            }
            filter_catalog();
            return true;
        }
        if ((id & 0xF0FF) == 0xd000 && id != 0xd000 && id <= 0xd900) {
            const uint16_t f = static_cast<uint16_t>(1u << (((id >> 8) & 0xF) - 1));
            m_buy_function = m_buy_function == f ? 0 : f;
            if (b.parent) {
                for (auto& c : b.parent->children) {
                    if ((c->id & 0xF000) == 0xd000) view.set_latched(c.get(), c.get() == &b && m_buy_function);
                }
            }
            filter_catalog();
            return true;
        }
    }
    if (b.id > 0xFFFF) {
    } else if ((b.id & 0xF0FF) == 0xa000 || (b.id & 0xF0FF) == 0xb010) {
        open_sort(view, b.id);
        return true;
    }
    log::info("{} isn't available yet", tip.empty() ? std::string_view("That button") : tip);
    return true;
}

void LiveHud::press(Key key)
{
    switch (key) {
    case Key::F1: set_mode(Mode::Live); break;
    case Key::F2: set_mode(m_mode == Mode::Buy && !m_options_open ? Mode::Live : Mode::Buy); break;
    case Key::F3: set_mode(m_mode == Mode::Build && !m_options_open ? Mode::Live : Mode::Build); break;
    case Key::F5: toggle_options(); break;
    case Key::C: m_action = Action::Snapshot; break;
    case Key::F4: log::info("Story Mode isn't available yet"); break;
    case Key::V: log::info("Video Capture isn't available yet"); break;
    }
}

void LiveHud::lay_out()
{
    // The puck sits in the corner; the Sim panel's bottom edge lines up with
    // the screen's, just right of the puck.
    const float puck_h = m_puck->height();
    m_puck_x = 0;
    m_puck_y = static_cast<float>(m_height) - puck_h;
    m_puck->set_offset(m_puck_x, m_puck_y);
    // The family tray (element 0x4BDEFFAB): a rail that rises from the puck's
    // top left, made of a rounded cap, a body that stretches and an elbow that
    // curves into the puck. The family's portraits stack up along it. With no
    // portraits there is nothing to hold, so it's hidden (left alone, the body's
    // short default length floats above the puck with no elbow).
    ui::Element* tray = m_puck->find(0x4BDEFFAB);
    ui::Element* tray_cap = tray ? tray->find(1) : nullptr;
    ui::Element* body = tray ? tray->find(2) : nullptr;
    ui::Element* elbow = tray ? tray->find(3) : nullptr;
    float column_h = 0;
    for (Member& m : m_family) column_h += m.view->height() + 2;
    const bool tray_shown = tray && tray_cap && body && elbow && !m_family.empty();
    show(tray, tray_shown);
    // The elbow's top, in the puck's drawn coordinates (the tray sits at y = -65
    // in the layout, the elbow 44 below that): portraits stack up from there.
    float fy = m_puck_y - 21;
    if (tray_shown) {
        const float elbow_top = -21; // relative to the puck's root
        const float body_h = column_h + 6;
        tray_cap->area = {0, 0, tray_cap->area.w, 13};
        body->area = {0, 13, body->area.w, body_h};
        elbow->area = {0, 13 + body_h, elbow->area.w, 46};
        elbow->set("winflag_visible", "yes");
        tray->area.y = elbow_top - 13 - body_h;
        tray->area.h = 13 + body_h + 46;
        fy = m_puck_y + elbow_top;
    }
    for (Member& m : m_family) {
        fy -= m.view->height() + 2;
        m.x = 4;
        m.y = fy;
        m.view->set_offset(m.x, m.y);
    }

    // The Sim panel's parts are laid out in its own coordinates: background
    // 0-316, front cap from 316, the mood meter and tabs at 433, the end cap.
    constexpr float kBottom = 283, kBandTop = 136, kBandHeight = 147;
    // The Wants and Fears panel fills the band after the front cap; the mood
    // meter, the tabs and the end cap follow it.
    constexpr float kWantsLeft = 343;
    // Its frame (the layout's widest picture) ends short of the layout's own
    // box; the mood section's frame (0x4906480B, 27 in from its holder at 433)
    // starts right where it ends, closing the Wants and Fears section off.
    float wants_right = m_wants->width();
    if (ui::Element* root = m_wants->root()) {
        float right = 0;
        for (auto& c : root->children) {
            if (c->get_image("image") && c->get_bool("winflag_visible", true)) right = std::max(right, c->area.x + c->area.w);
        }
        if (right > 0) wants_right = right;
    }
    const float shift = kWantsLeft + wants_right - (433 + 27);
    for (auto& [e, x] : m_after_wants) e->area.x = x + shift;
    const float mood_right = 520 + shift; // end of the mood meter and tabs
    // The Needs panel sits on the Sim panel's own band, which grows for it;
    // the other tabs' panels bring their own backgrounds and end the band.
    const bool needs_open = m_tab == Tab::Needs;
    ui::View* other = needs_open ? nullptr : tab_view(m_tab);
    const float needs_w = needs_open ? 347.0f : 0.0f;
    // Under another tab's panel the band runs on a little, so the panel's
    // rounded, notched left edge sits on it with no gap to the scene behind.
    const float under = other ? 24.0f : 0.0f;
    // With nothing open after it, the band stops where the end cap starts: the
    // cap is the mood section's background and the panel's rounded right end
    // (the tile is drawn after it, so running on would cover it).
    ui::Element* end = m_panel->find_caption("End Cap - Collapsed - No SubPanel");
    const bool ends = !needs_open && !other;
    // Another tab's panel takes the mood meter's place, as in the game: the
    // panel follows the tab buttons straight after the Wants and Fears.
    show(m_panel->find_caption("Mood SubPanel - collapsed"), !other);
    show(end, ends);
    const float band_right = ends && end ? end->area.x + 2 : mood_right + needs_w + under;
    if (ui::Element* tile = m_panel->find_caption("Background - Tile")) tile->area = {kWantsLeft, kBandTop, band_right - kWantsLeft, kBandHeight};
    ui::Element* cap = m_panel->find_caption("End Cap - Collapsed - SubPanel");
    // With another tab open the cap closes the band and its panel follows.
    show(cap, needs_open);
    if (cap) cap->area.x = mood_right + needs_w - 6;
    // The layout is drawn with its root's top left at (m_panel_x, m_panel_y);
    // the parts reach down to y = 283 within it.
    m_panel_x = 0;
    m_panel_y = static_cast<float>(m_height) - kBottom;
    m_panel->set_offset(m_panel_x, m_panel_y);

    m_wants_x = m_panel_x + kWantsLeft;
    m_wants_y = m_panel_y + kBandTop;
    m_wants->set_offset(m_wants_x, m_wants_y);

    // The Needs panel opens to the right of the mood meter, in the band.
    m_needs_x = m_panel_x + mood_right - 8;
    m_needs_y = m_panel_y + kBandTop + (kBandHeight - m_needs->height()) / 2;
    m_needs->set_offset(m_needs_x, m_needs_y);
    m_needs->set_visible(needs_open);

    // Options, Buy and Build: placed by their anchor where the Sim panel's is.
    if (ui::View* side = side_panel()) {
        const auto own = anchor(*side);
        const auto sim = anchor(*m_panel);
        const float ax = sim ? sim->first : 106, ay = sim ? sim->second : 277;
        m_side_x = m_panel_x + ax - (own ? own->first : 0);
        m_side_y = m_panel_y + ay - (own ? own->second : side->height());
        side->set_offset(m_side_x, m_side_y);
        if (side == m_build.get()) fit_build_end();
        if (side == m_buy.get() || side == m_build.get()) fit_catalog();
        if (side == m_buy.get()) fit_buy_end();
        if (side == m_options.get()) options_pages::attach(*side, m_side_x, m_side_y, m_option_page.get(), m_page_x, m_page_y);
    }

    // The other tabs' panels: the part showing starts where the mood meter
    // ends, its bottom on the band's.
    if (other) {
        PanelBox box{0, 0, other->width(), other->height()};
        switch (m_tab) {
        case Tab::Relationships: box = {12, 109, 487, 140}; break;
        case Tab::Career: box = {12, 0, 487, 140}; break;
        case Tab::Simology: box = {10, 85, 489, 172}; break;
        case Tab::Rewards: box = {3, 0, 496, 140}; break;
        default: break;
        }
        // With the mood meter hidden, the panel follows the tab buttons, its
        // tab reaching back to them as in the game.
        m_tab_x = m_panel_x + mood_right - 35 - box.x;
        m_tab_y = m_panel_y + kBottom - box.h - box.y;
        other->set_offset(m_tab_x, m_tab_y);
        // Its frame is 140 tall where the Sim panel's band is 147: stretched to
        // the band's height (from its bottom), the two frames run as one.
        const float bottom = m_panel_y + kBottom;
        m_tab_sy = kBandHeight / 140.0f;
        m_tab_ty = bottom * (1 - m_tab_sy);
        if (m_tab == Tab::Relationships) {
            // The Sims' cells across the collapsed panel's grid.
            for (size_t i = 0; i < m_relation_cells.size(); ++i) {
                m_relation_cells[i]->set_offset(m_tab_x + 96 + static_cast<float>(i) * 62, m_tab_y + 109 + 25);
            }
        }
    }
}

void LiveHud::draw(int width, int height)
{
    if (!m_loaded) return;
    m_width = width;
    m_height = height;
    lay_out();
    m_renderer->begin(width, height);
    if (ui::View* side = side_panel()) {
        // An options page under its panel: the panel's buttons on the page's block.
        if (m_option_page && side == m_options.get()) m_option_page->draw_at(m_page_x, m_page_y);
        side->draw_at(m_side_x, m_side_y);
    } else {
        m_panel->draw_at(m_panel_x, m_panel_y);
        m_wants->draw_at(m_wants_x, m_wants_y);
        if (m_wants_panel) m_wants_panel->draw(*m_wants, m_wants_x, m_wants_y);
    }
    if (m_wants_panel && side_panel()) m_wants_panel->hide();
    if (side_panel()) {
    } else if (m_tab == Tab::Needs) m_needs->draw_at(m_needs_x, m_needs_y);
    if (ui::View* other = !side_panel() && m_tab != Tab::Needs ? tab_view(m_tab) : nullptr) {
        m_renderer->set_transform(1, m_tab_sy, 0, m_tab_ty);
        other->draw_at(m_tab_x, m_tab_y);
        if (m_tab == Tab::Relationships) {
            for (size_t i = 0; i < m_relation_cells.size(); ++i) {
                m_relation_cells[i]->draw_at(m_tab_x + 96 + static_cast<float>(i) * 62, m_tab_y + 109 + 25);
            }
        }
        m_renderer->set_transform(1, 1, 0, 0);
    }
    m_puck->draw_at(m_puck_x, m_puck_y);
    for (Member& m : m_family) m.view->draw_at(m.x, m.y);
    draw_product();
    draw_queue();
    if (tray_shown()) m_notifications->draw(width, height);
    // The card of the want or fear under the mouse, over everything.
    if (m_wants_panel && !side_panel() && m_info.sim) m_wants_panel->draw_card(width, height);
    // The family tree popup, over the rest.
    if (family_tree_open()) m_family_tree->draw(width, height);
    if (food_dialog_open()) m_food_dialog->draw(width, height);
    if (question_open()) m_question->draw(width, height);
    // The tooltip of the button under the mouse.
    const std::string tip = tooltip();
    if (!tip.empty() && m_font) {
        // The game's tooltip style.
        ui::Font* font = m_styles->font("TooltipText") ? m_styles->font("TooltipText") : m_font;
        const float size = m_styles->size("TooltipText"), w = font->measure(tip, size) + 12, h = font->line_height(size) + 6;
        float x = std::min(m_mouse_x + 14, static_cast<float>(width) - w), y = std::max(0.0f, m_mouse_y - h - 6);
        m_renderer->fill_rect({x, y, w, h}, {250, 250, 220, 235});
        m_renderer->fill_rect({x, y, w, 1}, {60, 60, 90, 255});
        m_renderer->fill_rect({x, y + h - 1, w, 1}, {60, 60, 90, 255});
        font->draw(tip, x + 6, y + 3, size, {20, 20, 60, 255});
    }
    m_renderer->flush();
}

void LiveHud::draw_meter(const ui::Element& e, float x, float y, float w, float h)
{
    const std::string_view caption = e.get("caption").value_or("");
    // The mood meter: drawn over its background, under its glass overlay.
    if (caption == "bg" && e.parent && e.parent->get("caption").value_or("") == "needs meter - collapsed") {
        // The game's fill picture (000B0160) holds the meter for every mood
        // side by side, a column each: green rising from the middle when good,
        // red falling from it when bad. Its column for the mood, in the tube's
        // shape (000B0725), takes the tube's place.
        const float mood = m_info.sim && m_info.motives_known ? m_info.motives[3] : 0.0f;
        const Image* fill = ui_image(0x000b0160);
        const Image* tube = ui_image(0x000b0725);
        if (!fill || !tube || fill->height < tube->height) return;
        const int column = static_cast<int>(std::lround(std::clamp((mood + 100.0f) / 200.0f, 0.0f, 1.0f) * static_cast<float>(fill->width - 1)));
        if (column == m_mood_column) return;
        m_mood_column = column;
        std::vector<uint8_t> rgba(tube->rgba);
        for (int py = 0; py < tube->height; ++py) {
            const uint8_t* f = &fill->rgba[(static_cast<size_t>(py) * fill->width + column) * 4];
            // The picture's own blue is the empty tube.
            if (f[0] == 90 && f[1] == 97 && f[2] == 171) continue;
            for (int px = 0; px < tube->width; ++px) {
                uint8_t* o = &rgba[(static_cast<size_t>(py) * tube->width + px) * 4];
                o[0] = f[0], o[1] = f[1], o[2] = f[2];
            }
        }
        m_panel->set_element_image(&e, tube->width, tube->height, rgba);
        return;
    }
    // A Needs bar: the game's motive cell (0x4906500B) in its place, its name
    // above its bar. The bar shows one 9-pixel row of the game's colour strip
    // (000B2060): the fuller the motive, the lower the row, whose green part
    // reaches further and whose rest turns from grey to yellow to red as it empties.
    const int motive = motive_of(caption);
    if (motive < 0 || e.clsid != "GZWinGen") return;
    auto& cell = m_motive_cells[&e];
    if (!cell) {
        cell = std::make_unique<ui::View>(m_renderer, m_resources);
        cell->set_font(m_font, m_styles);
        cell->set_language(m_language);
        std::string error;
        if (!cell->load(ResourceKey{type_ids::UIScript, kUiGroup, 0x4906500B, 0}, error)) {
            log::warn("Motive bar unavailable: {}", error);
            return;
        }
        if (ui::Element* name = cell->find(0x00000008)) cell->set_text(name, std::string(caption));
    }
    if (!cell->loaded()) return;
    // The trend chevrons: green on the right as the need rises, red on the
    // left as it falls, more of them the faster it goes.
    const float rate = m_info.motive_rates[static_cast<size_t>(motive)];
    const int arrows = rate == 0 ? 0 : std::abs(rate) < 30.0f ? 1 : std::abs(rate) < 90.0f ? 2 : 3;
    for (int i = 0; i < 3; ++i) {
        show(cell->find(static_cast<uint32_t>(3 - i)), rate > 0 && i < arrows); // 3 is nearest the bar
        show(cell->find(static_cast<uint32_t>(4 + i)), rate < 0 && i < arrows); // and 4
    }
    // The bar: one row of the game's colour strip (000B2060), the fuller the
    // need the lower the row. Each row is green up to the need's level and
    // grey, yellow or red past it, so the fill ends square. It takes the shape
    // of the bar's own picture (000B2050), rounded ends and all.
    const float v = m_info.motives_known ? std::clamp((m_info.motives[static_cast<size_t>(motive)] + 100.0f) / 200.0f, 0.0f, 1.0f) : 0.0f;
    const Image* strip = ui_image(0x000b2060);
    const Image* shape = ui_image(0x000b2050);
    ui::Element* bar = cell->find(0x00000007);
    if (strip && shape && bar && strip->width >= shape->width) {
        const int row = static_cast<int>(std::lround(v * static_cast<float>(strip->height - 1)));
        int& shown = m_motive_rows[&e];
        if (shown != row + 1) {
            shown = row + 1;
            std::vector<uint8_t> rgba(shape->rgba);
            const uint8_t* line = &strip->rgba[static_cast<size_t>(row) * strip->width * 4];
            for (int py = 0; py < shape->height; ++py) {
                for (int px = 0; px < shape->width; ++px) {
                    uint8_t* o = &rgba[(static_cast<size_t>(py) * shape->width + px) * 4];
                    o[0] = line[px * 4], o[1] = line[px * 4 + 1], o[2] = line[px * 4 + 2];
                }
            }
            for (auto& c : bar->children) {
                if (c->id == 3) cell->set_element_image(c.get(), shape->width, shape->height, rgba);
            }
        }
    }
    // The cell's elements sit side by side with no root of their own: the view
    // measures from the first, so it's drawn that far in.
    const ui::Element* first = cell->root();
    cell->draw_at(x + (first ? first->area.x : 0), y + (first ? first->area.y : 0));
    (void)w;
    (void)h;
}

const genie::Image* LiveHud::ui_image(uint32_t instance)
{
    auto it = m_ui_images.find(instance);
    if (it == m_ui_images.end()) {
        std::optional<genie::Image> image;
        std::string error;
        if (auto data = m_resources.read(ResourceKey{type_ids::Image, 0x499db772, instance, 0}, error)) image = decode_image(*data, error);
        if (!image) log::warn("UI image {:08X} unavailable: {}", instance, error);
        it = m_ui_images.emplace(instance, std::move(image)).first;
    }
    return it->second ? &*it->second : nullptr;
}

std::vector<ui::View*> LiveHud::active_views() const
{
    std::vector<ui::View*> out{m_puck.get()};
    for (const Member& m : m_family) out.push_back(m.view.get());
    if (ui::View* side = side_panel()) {
        out.push_back(side);
        if (m_option_page && side == m_options.get()) out.push_back(m_option_page.get());
        return out;
    }
    out.push_back(m_panel.get());
    out.push_back(m_wants.get());
    if (ui::View* v = tab_view(m_tab)) out.push_back(v);
    if (m_tab == Tab::Relationships) {
        for (const auto& c : m_relation_cells) out.push_back(c.get());
    }
    return out;
}

float LiveHud::view_y(const ui::View* v, float y) const
{
    // The open tab's panel (and its cells) is drawn stretched: the mouse
    // goes back through the stretch to find what's under it.
    bool stretched = !side_panel() && m_tab != Tab::Needs && v == tab_view(m_tab);
    for (const auto& c : m_relation_cells) stretched = stretched || (m_tab == Tab::Relationships && v == c.get());
    return stretched && m_tab_sy != 0 ? (y - m_tab_ty) / m_tab_sy : y;
}

bool LiveHud::mouse_move(float x, float y)
{
    if (!m_loaded) return false;
    m_mouse_x = x;
    m_mouse_y = y;
    if (question_open()) {
        m_question->mouse_move(x, y);
        return true;
    }
    if (food_dialog_open()) {
        m_food_dialog->mouse_move(x, y);
        return true;
    }
    if (family_tree_open()) {
        m_family_tree->mouse_move(x, y);
        return true;
    }
    // The notifications sit over everything else in the top right.
    if (tray_shown() && m_notifications->mouse_move(x, y)) {
        for (ui::View* v : active_views()) v->on_mouse_move(-1, -1);
        return true;
    }
    bool over = false;
    for (ui::View* v : active_views()) {
        v->on_mouse_move(x, view_y(v, y));
        over = over || v->covers(x, view_y(v, y));
    }
    m_queue_hover = queue_at(x, y);
    over = over || m_queue_hover >= 0;
    if (m_wants_panel) {
        const bool live = !side_panel();
        m_wants_panel->mouse_move(live ? x : -1, live ? y : -1);
    }
    m_catalog_hover.reset();
    if (m_mode != Mode::Live && !m_options_open) {
        for (const CatalogCell& c : m_catalog_cells) {
            if (x >= c.box.x && y >= c.box.y && x < c.box.x + c.box.w && y < c.box.y + c.box.h) m_catalog_hover = c.item;
        }
    }
    return over;
}

std::optional<std::pair<bool, size_t>> LiveHud::want_slot_at(float x, float y) const
{
    if (!m_loaded || !m_wants_panel || side_panel() || !m_info.sim) return std::nullopt;
    return m_wants_panel->slot_at(x, y);
}

bool LiveHud::mouse_down(float x, float y)
{
    if (!m_loaded) return false;
    if (question_open()) {
        m_question->mouse_down(x, y);
        return true;
    }
    if (food_dialog_open()) {
        m_food_dialog->mouse_down(x, y);
        return true;
    }
    if (family_tree_open()) {
        m_family_tree->mouse_down(x, y);
        return true;
    }
    if (tray_shown() && m_notifications->mouse_down(x, y)) return true;
    m_queue_pressed = queue_at(x, y);
    if (m_queue_pressed >= 0) return true;
    bool over = false;
    for (ui::View* v : active_views()) {
        v->on_mouse_down(x, view_y(v, y));
        over = over || v->covers(x, view_y(v, y));
    }
    return over;
}

void LiveHud::show_wall_display()
{
    if (!m_puck) return;
    // The four buttons share one place on the puck; the current mode's shows.
    const int mode = std::clamp(m_info.wall_mode, 0, 3);
    for (int k = 0; k < 4; ++k) show(m_puck->find(kWallsButton + static_cast<uint32_t>(k)), k == mode);
    if (ui::Element* flyout = m_puck->find(kWallsFlyout)) {
        show(flyout, m_walls_open);
        // The flyout's buttons, 1 to 4: down, cutaway, up, roof; the current one held down.
        for (auto& c : flyout->children) {
            if (c->id >= 1 && c->id <= 4) m_puck->set_latched(c.get(), static_cast<int>(c->id) - 1 == mode);
        }
    }
}

bool LiveHud::mouse_up(float x, float y, std::optional<NeighborhoodView::HudCommand>& command, int& sim)
{
    using C = NeighborhoodView::HudCommand;
    if (!m_loaded) return false;
    if (question_open()) {
        m_question->mouse_up(x, y);
        return true;
    }
    if (food_dialog_open()) {
        m_food_dialog->mouse_up(x, y);
        return true;
    }
    if (family_tree_open()) {
        m_family_tree->mouse_up(x, y);
        return true;
    }
    if (tray_shown() && m_notifications->mouse_up(x, y)) return true;
    // Any click closes the walls flyout, unless it opens it.
    const bool walls_were_open = m_walls_open;
    m_walls_open = false;
    bool over = false;
    for (ui::View* v : active_views()) over = over || v->covers(x, view_y(v, y));
    // An action in the queue: cancelled.
    if (m_queue_pressed >= 0) {
        const int pressed = std::exchange(m_queue_pressed, -1);
        if (queue_at(x, y) == pressed) {
            command = C::CancelAction;
            sim = pressed;
            if (m_sound) m_sound(ui::View::kDefaultClickSound);
        }
        return true;
    }
    for (Member& m : m_family) {
        if (m.view->on_mouse_up(x, y)) {
            command = C::SelectSim;
            sim = m.walker;
        }
    }
    // An options page sits over the options panel: it gets the click first.
    if (ui::View* side = side_panel()) {
        bool done = false;
        if (m_option_page && side == m_options.get() && m_option_page->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_option_page->clicked()) handle_side_click(*m_option_page, *b);
            done = true;
        }
        if (!done && side->on_mouse_up(x, y)) {
            if (const ui::Element* b = side->clicked()) handle_side_click(*side, *b);
        }
        if (m_side_command) {
            command = m_side_command;
            m_side_command.reset();
        }
        // A catalog object: picked up to be placed.
        if ((side == m_buy.get() || side == m_build.get()) && m_catalog_hover) {
            m_catalog_picked = m_catalog_hover;
            if (m_sound) m_sound(ui::View::kDefaultClickSound);
            const BuyItem& item = m_catalog[*m_catalog_picked];
            if (m_mode == Mode::Buy && m_pick_handler && m_pick_handler(item)) {
                log::info("Picked {} ({}) to place", item.name, money(item.price));
            } else if (m_mode == Mode::Build && m_build_pick_handler && m_build_pick_handler(item)) {
                log::info("Picked {} ({}) to build with", item.name, money(item.price));
            } else {
                m_catalog_picked.reset();
                log::info("Picked {} ({}); it can't be placed {}", item.name, money(item.price), m_mode == Mode::Buy ? "now" : "yet");
            }
        }
    }
    if (m_puck->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_puck->clicked()) {
            // The walls flyout's choices: down, cutaway, up, roof.
            const bool flyout_choice = b->parent && b->parent->id == kWallsFlyout && b->id >= 1 && b->id <= 4;
            if (flyout_choice) {
                constexpr C choices[] = {C::WallsDown, C::WallsCutaway, C::WallsUp, C::Roof};
                command = choices[b->id - 1];
            } else switch (b->id) {
            case 0x00001000: command = C::RotateRight; break;
            case 0x00001001: command = C::RotateLeft; break;
            case 0x00001002: command = C::ZoomIn; break;
            case 0x00001003: command = C::ZoomOut; break;
            // The Wall Display button (whichever mode's picture shows) opens its flyout.
            case kWallsButton: case kWallsButton + 1: case kWallsButton + 2: case kWallsButton + 3:
                m_walls_open = !walls_were_open;
                break;
            case kLiveButton: press(Key::F1); break;
            case kBuyButton: press(Key::F2); break;
            case kBuildButton: press(Key::F3); break;
            case kStoryButton: press(Key::F4); break;
            case kOptionsButton: press(Key::F5); break;
            case kSnapshotButton: press(Key::C); break;
            case kVideoButton: press(Key::V); break;
            case 0x00003000: break; // Funds: its tip says it all
            default: {
                // The floor buttons, known by their tips ("... - Page Up").
                const std::string_view tip = b->get("tiptext").value_or("");
                if (tip.find("Page Up") != std::string_view::npos) command = C::FloorUp;
                else if (tip.find("Page Down") != std::string_view::npos) command = C::FloorDown;
                else log::info("{} isn't available yet", tip.empty() ? std::string_view("That button") : tip);
                break;
            }
            }
        }
    }
    if (!side_panel() && m_panel->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_panel->clicked()) {
            const std::string_view tip = b->get("tiptext").value_or("");
            if (tip == "Pause - P") command = C::Pause;
            else if (tip == "Normal Speed - 1") command = C::Speed1;
            else if (tip == "High Speed - 2") command = C::Speed2;
            else if (tip == "Ultra Speed - 3") command = C::Speed3;
            else {
                // A tab: opens its panel, or closes it when it's open.
                const std::string_view caption = b->get("caption").value_or("");
                const std::pair<std::string_view, Tab> tabs[] = {{"needs", Tab::Needs}, {"relationship", Tab::Relationships},
                    {"job", Tab::Career}, {"simology", Tab::Simology}, {"rewards", Tab::Rewards}};
                bool known = false;
                for (const auto& [name, tab] : tabs) {
                    if (caption != name) continue;
                    known = true;
                    if (m_tab == tab || !m_info.sim || !tab_view(tab)) m_tab = Tab::None;
                    else m_tab = tab;
                    m_relation_page = 0;
                    m_cell_relation.clear();
                }
                if (!known) log::info("{} isn't available yet", tip.empty() ? std::string_view("That button") : tip);
                // Fill the panel now so it draws right away.
                update(m_info);
            }
        }
    }
    if (ui::View* v = !side_panel() && m_tab != Tab::Needs ? tab_view(m_tab) : nullptr; v && v->on_mouse_up(x, view_y(v, y))) {
        if (const ui::Element* b = v->clicked()) {
            if (m_tab == Tab::Relationships) {
                switch (b->id) {
                case 0x00001004: --m_relation_page; break;
                case 0x00001005: ++m_relation_page; break;
                case 0x0ba16779: m_relation_filter = Filter::Family; m_relation_page = 0; break;
                case 0x0ba16778: m_relation_filter = Filter::Friends; m_relation_page = 0; break;
                case 0x0ba16776: m_relation_filter = Filter::Household; m_relation_page = 0; break;
                case 0x0ba16777: m_relation_filter = Filter::All; m_relation_page = 0; break;
                case 0x0ba1677f: open_family_tree(); break;
                default: log::info("{} isn't available yet", b->get("tiptext").value_or("That button")); break;
                }
                fill_relations();
            } else if (m_tab == Tab::Rewards && (b->id == 0x70000000 || b->id == 0xa0000000)) {
                m_rewards_view = RewardsView::Inventory;
                fill_rewards();
            } else if (m_tab == Tab::Rewards && b->id == 0xb0000000) {
                m_rewards_view = RewardsView::Career;
                fill_rewards();
            } else if (m_tab == Tab::Rewards && b->parent && b->parent->id == 0xc0000000) {
                m_rewards_view = m_rewards_view == RewardsView::Aspiration ? RewardsView::Inventory : RewardsView::Aspiration;
                fill_rewards();
            } else {
                log::info("{} isn't available yet", b->get("tiptext").value_or("That button"));
            }
        }
    }
    return over;
}

std::string LiveHud::tooltip() const
{
    if (question_open()) return {};
    if (food_dialog_open()) return m_food_dialog->tooltip();
    if (family_tree_open()) return m_family_tree->tooltip();
    // An action in the queue: its name.
    if (m_queue_hover >= 0 && static_cast<size_t>(m_queue_hover) < m_info.queue.size()) return m_info.queue[static_cast<size_t>(m_queue_hover)].name;
    // Topmost first.
    std::vector<ui::View*> views = active_views();
    std::reverse(views.begin(), views.end());
    for (const ui::View* v : views) {
        if (const ui::Element* e = v->hovered()) {
            std::string tip(e->get("tiptext").value_or(""));
            // "Title|description|||tip layout": the title.
            if (const size_t bar = tip.find('|'); bar != std::string::npos) tip.resize(bar);
            if (!tip.empty()) {
                // "Skills &amp; Career"
                for (size_t at; (at = tip.find("&amp;")) != std::string::npos;) tip.replace(at, 5, "&");
                return tip;
            }
        }
    }
    return {};
}

} // namespace genie

namespace genie {

void LiveHud::filter_catalog()
{
    // Buy mode's catalog strip opens once a category is picked; until then
    // the sort panel ends at its own rounded cap.
    if (m_buy) show(m_buy->find(0x898f42cd), m_buy_by_room ? m_buy_room != 0 : m_buy_function != 0);
    if (!m_catalog_loaded) {
        if (m_mode == Mode::Live) return; // read when Buy or Build mode first opens
        m_catalog_loaded = true;
        m_catalog = load_buy_catalog(m_resources, m_language);
        add_build_tools();
        log::info("Buy catalog: {} objects", m_catalog.size());
    }
    m_catalog_shown.clear();
    for (size_t i = 0; i < m_catalog.size(); ++i) {
        const BuyItem& it = m_catalog[i];
        if (m_mode == Mode::Build) {
            if (build_shows(it, m_build_category, m_build_subsort)) m_catalog_shown.push_back(i);
            continue;
        }
        if (it.build) continue;
        if (m_buy_by_room) {
            if (!m_buy_room || !(it.room_sort & m_buy_room)) continue;
            if (m_buy_function && !(it.function_sort & m_buy_function)) continue;
        } else {
            if (!m_buy_function || !(it.function_sort & m_buy_function)) continue;
            if (m_buy_subsort != 0xFFFF && !(it.function_subsort & m_buy_subsort)) continue;
        }
        m_catalog_shown.push_back(i);
    }
    m_catalog_page = 0;
    m_catalog_hover.reset();
    m_catalog_cells.clear();
    // A pick the catalog no longer shows is put down (Build mode's tool with it).
    if (m_mode == Mode::Build && m_catalog_picked && std::find(m_catalog_shown.begin(), m_catalog_shown.end(), *m_catalog_picked) == m_catalog_shown.end()) {
        m_catalog_picked.reset();
    }
}

void LiveHud::add_build_tools()
{
    // The Wall Tool category's tools, as walls.txt lists them: names, prices
    // and descriptions in Build.package's catalog strings (STR# 0x81, three
    // lines each: price, name, description), pictures in ui.package.
    // Other text packages use the same key, so it's read from Build.package
    // itself (the last one: a pack's replaces the base game's).
    // The Terrain category's Elevation tools (terrainSculptBrushes.txt and
    // userToolProxies.txt) are STR# 0x80's, the same way.
    std::unordered_map<uint32_t, std::vector<std::string>> lines;
    for (const auto& p : m_resources.packages()) {
        if (p->path().filename() != "Build.package") continue;
        for (const auto& e : p->entries()) {
            if (e.key.type != type_ids::TextList || (e.key.instance != 0x81 && e.key.instance != 0x80 && e.key.instance != 0x8c && e.key.instance != 0x8a && e.key.instance != 0x85)) continue;
            std::string error;
            auto data = p->read(e, error);
            auto t = data ? StringTable::parse(*data, error) : std::nullopt;
            if (!t) continue;
            auto& list = lines[e.key.instance];
            list.clear();
            for (size_t i = 0; i < t->count(1); ++i) list.push_back(t->get(i, m_language).value_or(""));
        }
    }
    auto line = [&](uint32_t list, size_t i, const char* fallback) {
        const auto& l = lines[list];
        return i < l.size() && !l[i].empty() ? l[i] : std::string(fallback);
    };
    struct Tool {
        const char* tool;
        uint32_t list;
        size_t text;
        uint32_t thumbnail;
        const char* name;
        const char* price;
    };
    for (const Tool& t : {Tool{"wall", 0x81, 0, 0xe9261348, "Wall Tool", "70"}, Tool{"room", 0x81, 3, 0xe9261347, "Room Tool", "70"},
             Tool{"raise", 0x80, 0, 0xe9261349, "Raise Terrain Tool", "1"}, Tool{"lower", 0x80, 3, 0xe9261350, "Lower Terrain Tool", "1"},
             Tool{"level", 0x80, 6, 0xe9261341, "Level Terrain Tool", "1"}, Tool{"smooth", 0x80, 9, kSmoothToolThumbnail, "Smooth Terrain Tool", "1"},
             // The Water Tool (STR# 0x85).
             Tool{"water", 0x85, 0, 0xe9261340, "Water Tool", "1"},
             // Roofing's roof types (roofs.txt), STR# 0x8C: "roof:" and RoofEntry's type.
             Tool{"roof:1", 0x8c, 0, 0xe9261580, "Shed Gabled Roof", "0"}, Tool{"roof:2", 0x8c, 3, 0xe9261585, "Shed Hipped Roof", "0"},
             Tool{"roof:4", 0x8c, 6, 0xe9261565, "Long Gabled Roof", "0"}, Tool{"roof:3", 0x8c, 9, 0xe9261560, "Short Gabled Roof", "0"},
             Tool{"roof:5", 0x8c, 12, 0xe9261570, "Hipped Roof", "0"}, Tool{"roof:6", 0x8c, 15, 0xe9261575, "Mansard Roof", "0"},
             // Foundations & Decks (deckfoundations.txt), STR# 0x8A; pictured by their coverings.
             Tool{"foundation", 0x8a, 0, 0xF0D70001, "Foundation", "4"}, Tool{"deck", 0x8a, 6, 0xF0D70002, "Latticed Deck", "3"},
             Tool{"pool", 0x8a, 18, 0xF0D70003, "Swimming Pool Tool", "75"}}) {
        BuyItem item;
        item.kind = BuyItem::Kind::Tool;
        item.build = true;
        item.tool = t.tool;
        item.guid = t.thumbnail;
        item.name = line(t.list, t.text + 1, t.name);
        item.description = line(t.list, t.text + 2, "");
        item.price = std::atoi(line(t.list, t.text, t.price).c_str());
        if (item.tool == "foundation") item.material = "wall_brick_base", item.subsort = "wall";
        if (item.tool == "deck") item.material = "floor_deckDarkRedwood", item.subsort = "floor";
        if (item.tool == "pool") item.material = "floor_poolroundedlipblue", item.subsort = "floor";
        m_catalog.push_back(std::move(item));
    }
}

namespace {

// The Smooth Terrain Tool's picture, in the other terrain tools' style: a
// rolling mound of ground, pale blue edged in navy, on nothing.
std::vector<uint8_t> smooth_tool_picture(int size)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 0);
    const float s = static_cast<float>(size) / 128;
    auto top = [&](float x) { return (66 - 16 * std::sin((x / s - 10) / 108 * 6.2831853f)) * s; };
    auto inside = [&](float x, float y) {
        if (x < 8 * s || x > 120 * s || y > 116 * s) return false;
        return y >= top(x);
    };
    const int edge = static_cast<int>(std::lround(8 * s));
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            uint8_t* p = &rgba[(static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4];
            const float fx = static_cast<float>(x) + 0.5f, fy = static_cast<float>(y) + 0.5f;
            if (!inside(fx, fy)) continue;
            // The navy rim: within `edge` of the outside.
            bool rim = false;
            for (int dy = -edge; dy <= edge && !rim; ++dy) {
                for (int dx = -edge; dx <= edge && !rim; ++dx) {
                    if (dx * dx + dy * dy <= edge * edge && !inside(fx + static_cast<float>(dx), fy + static_cast<float>(dy))) rim = true;
                }
            }
            p[0] = rim ? 5 : 174;
            p[1] = rim ? 6 : 189;
            p[2] = rim ? 113 : 255;
            p[3] = 255;
        }
    }
    return rgba;
}

} // namespace

const gfx::Texture* LiveHud::thumbnail(const BuyItem& item)
{
    if (auto it = m_thumbs.find(item.guid); it != m_thumbs.end()) return it->second.get();
    if (item.kind == BuyItem::Kind::Tool && item.guid == kSmoothToolThumbnail) {
        const std::vector<uint8_t> rgba = smooth_tool_picture(128);
        return (m_thumbs[item.guid] = m_renderer->create_texture(128, 128, rgba.data())).get();
    }
    if (item.kind == BuyItem::Kind::Tool) {
        // The game's own picture of the tool, in ui.package.
        std::string error;
        auto data = m_resources.read(ResourceKey{type_ids::Image, kToolThumbnailGroup, item.guid, 0}, error);
        auto img = data ? decode_image(*data, error) : std::nullopt;
        if (img) return (m_thumbs[item.guid] = m_renderer->create_texture(img->width, img->height, img->rgba.data())).get();
        // Tools the game draws no picture for are shown by their covering.
        if (item.material.empty()) {
            m_thumbs_failed.insert(item.guid);
            return nullptr;
        }
    }
    if (m_thumbs_failed.contains(item.guid) || !m_thumbnailer || m_thumbs_this_frame >= 4) return nullptr;
    ++m_thumbs_this_frame;
    constexpr int kSize = 64;
    std::vector<uint8_t> rgba;
    if (!m_thumbnailer(item, kSize, rgba)) {
        m_thumbs_failed.insert(item.guid);
        return nullptr;
    }
    return (m_thumbs[item.guid] = m_renderer->create_texture(kSize, kSize, rgba.data())).get();
}

void LiveHud::fit_buy_end()
{
    // With the catalog closed, the sort panel's green runs on past its last
    // button and ends in its rounded cap (the layout leaves that edge to the
    // catalog, which starts where the cap is).
    ui::Element* catalog = m_buy ? m_buy->find(0x898f42cd) : nullptr;
    ui::Element* repeat = m_buy ? m_buy->find(0x4cc48aa6) : nullptr;
    ui::Element* cap = m_buy ? m_buy->find(0x4cc48aa4) : nullptr;
    if (!catalog || !repeat || !cap) return;
    auto original = [&](ui::Element* e) -> ui::Rect {
        auto it = m_catalog_layout.find(e);
        if (it == m_catalog_layout.end()) it = m_catalog_layout.emplace(e, e->area).first;
        return it->second;
    };
    const ui::Rect r0 = original(repeat), c0 = original(cap);
    repeat->area = r0;
    cap->area = c0;
    if (catalog->get_bool("winflag_visible", true)) return;
    // The right edge of the shown sort buttons, in the panel's coordinates.
    float right = 0;
    auto walk = [&](auto& self, const ui::Element& e, float ox) -> void {
        if (!e.get_bool("winflag_visible", true)) return;
        const float x = ox + e.area.x;
        if (e.clsid == "GZWinBtn") right = std::max(right, x + e.area.w);
        for (auto& c : e.children) self(self, *c, x);
    };
    for (uint32_t sorts : {0x00000a00u, 0x00000c00u}) {
        if (ui::Element* e = m_buy->find(sorts); e && e->parent == repeat->parent) walk(walk, *e, 0);
    }
    const float x = std::max(c0.x, std::ceil(right) + 2);
    cap->area.x = x;
    repeat->area.w = x - r0.x;
}

void LiveHud::fit_build_end()
{
    // The panel's pieces join end to end, as the game attaches them: the
    // background stretches to the open sort's right edge, the end cap follows
    // it and the catalog follows the cap. Worked out from where the layout
    // puts each piece, so switching sorts never leaves a piece behind.
    ui::Element* holder = m_build ? m_build->find(0x000000a8) : nullptr;
    ui::Element* tile = m_build ? m_build->find(0x000000b4) : nullptr;
    ui::Element* cap = m_build ? m_build->find(0x000000b5) : nullptr;
    if (!holder || !tile || !cap) return;
    auto original = [&](ui::Element* e) -> ui::Rect {
        auto it = m_catalog_layout.find(e);
        if (it == m_catalog_layout.end()) it = m_catalog_layout.emplace(e, e->area).first;
        return it->second;
    };
    const ui::Rect h0 = original(holder), t0 = original(tile), c0 = original(cap);
    tile->area = t0;
    cap->area = c0;
    const ui::Element* sort = nullptr;
    for (auto& c : holder->children) {
        // The top level (0xa000) or a category's sort (0xb?00), whichever shows.
        const bool is_sort = c->id == 0xa000 || (c->id & 0xF0FF) == 0xb000;
        if (is_sort && c->get_bool("winflag_visible", true)) sort = c.get();
    }
    if (!sort) return;
    const float right = h0.x + sort->area.x + sort->area.w;
    tile->area.w = std::max(0.0f, right - t0.x);
    cap->area.x = std::max(right, t0.x);
    m_build_catalog_x = cap->area.x - 1;
}

void LiveHud::fit_catalog()
{
    ui::View* side = side_panel();
    if (!side || (side != m_buy.get() && side != m_build.get())) return;
    ui::Element* catalog = side->find(side == m_buy.get() ? 0x898f42cd : 0xad502bbf);
    if (!catalog || !catalog->parent) return;
    ui::Element* root = catalog->parent;
    // Remembered once: the parts where the layout puts them.
    auto original = [&](ui::Element* e) -> ui::Rect {
        auto it = m_catalog_layout.find(e);
        if (it == m_catalog_layout.end()) it = m_catalog_layout.emplace(e, e->area).first;
        return it->second;
    };
    original(root);
    original(catalog);
    for (auto& holder : catalog->children) {
        original(holder.get());
        for (auto& c : holder->children) original(c.get());
    }
    // The grid of pictures: three columns in the layout.
    ui::Element* grid = catalog->find(0x00001006);
    if (!grid) return;
    const float cell = original(grid).w / 3;
    // As many columns as fit before the window's right edge.
    const ui::Rect r0 = original(root), c0 = original(catalog);
    // Build mode's catalog follows its sort panel (fit_build_end); Buy's stays put.
    const float cx = side == m_build.get() && m_build_catalog_x ? *m_build_catalog_x : c0.x;
    const float room = static_cast<float>(m_width) - 8 - (m_side_x + r0.x + cx + c0.w);
    const int columns = std::clamp(3 + static_cast<int>(std::floor(room / cell)), 3, kCatalogColumns);
    const float extra = static_cast<float>(columns - 3) * cell;
    root->area = r0;
    root->area.w += extra;
    catalog->area = c0;
    catalog->area.x = cx;
    catalog->area.w += extra;
    // The roof options sit just past the catalog's end.
    if (ui::Element* roof = side == m_build.get() ? side->find(0x000000ac) : nullptr) {
        roof->area = original(roof);
        roof->area.x += cx - c0.x + extra;
    }
    // In each of its two sizes: what spans the grid stretches with it (the
    // background's middle, the grid, the scroll bar), what's right of it moves.
    for (auto& holder : catalog->children) {
        holder->area = original(holder.get());
        ui::Element* own_grid = nullptr;
        for (auto& c : holder->children) {
            if ((c->id & 0x0FFF) == 0x006) own_grid = c.get();
        }
        if (!own_grid) continue;
        holder->area.w += extra;
        const ui::Rect og = original(own_grid);
        const float middle = og.x + og.w / 2;
        for (auto& c : holder->children) {
            const ui::Rect r = original(c.get());
            c->area = r;
            if (r.x >= middle) c->area.x += extra;
            else if (r.x + r.w > middle) c->area.w += extra;
        }
    }
    if (columns != m_catalog_columns) {
        m_catalog_columns = columns;
        const int pages = std::max<int>(1, static_cast<int>((m_catalog_shown.size() + catalog_page_size() - 1) / catalog_page_size()));
        m_catalog_page = std::clamp(m_catalog_page, 0, pages - 1);
    }
}

void LiveHud::draw_catalog(const ui::Element& holder, float x, float y)
{
    // The grid: the holder's hidden "thumbnails" box (0x?006), in columns
    // and rows (the layout's kCollapsedColumns/Rows), each picture square
    // in its cell.
    const ui::Element* grid = nullptr;
    for (auto& c : holder.children) {
        if ((c->id & 0x0FFF) == 0x006) grid = c.get();
    }
    m_catalog_cells.clear();
    if (!grid) return;
    const int columns = m_catalog_columns, rows = m_catalog_expanded ? 4 : 2;
    const float gx = x + grid->area.x, gy = y + grid->area.y;
    const float cw = grid->area.w / columns, ch = grid->area.h / rows;
    const float side = std::min(cw, ch) - 2;
    const size_t first = static_cast<size_t>(m_catalog_page) * catalog_page_size();
    for (size_t k = 0; k < catalog_page_size() && first + k < m_catalog_shown.size(); ++k) {
        const size_t item = m_catalog_shown[first + k];
        const int col = static_cast<int>(k) % columns, row = static_cast<int>(k) / columns;
        const gfx::FRect box{std::floor(gx + col * cw + (cw - side) / 2), std::floor(gy + row * ch + (ch - side) / 2), side, side};
        m_catalog_cells.push_back({box, item});
        const bool hover = m_catalog_hover && *m_catalog_hover == item;
        const bool picked = m_catalog_picked && *m_catalog_picked == item;
        if (picked) m_renderer->fill_rect(box, {255, 236, 140, 150});
        else if (hover) m_renderer->fill_rect(box, {255, 255, 255, 90});
        auto t = m_thumbs.find(m_catalog[item].guid);
        if (t != m_thumbs.end()) m_renderer->draw(*t->second, nullptr, box);
        // A frame too, which shows over a covering's square picture.
        if (hover || picked) {
            const gfx::Color c = picked ? gfx::Color{240, 200, 40, 255} : gfx::Color{255, 255, 255, 220};
            m_renderer->fill_rect({box.x - 1, box.y - 1, box.w + 2, 2}, c);
            m_renderer->fill_rect({box.x - 1, box.y + box.h - 1, box.w + 2, 2}, c);
            m_renderer->fill_rect({box.x - 1, box.y, 2, box.h}, c);
            m_renderer->fill_rect({box.x + box.w - 1, box.y, 2, box.h}, c);
        }
    }
    // Where the list is: the scroll bar's thumb.
    const ui::Element* bar = nullptr;
    for (auto& c : holder.children) {
        if ((c->id & 0x0FFF) == 0x008) bar = c.get();
    }
    const int pages = std::max<int>(1, static_cast<int>((m_catalog_shown.size() + catalog_page_size() - 1) / catalog_page_size()));
    if (bar && pages > 1) {
        const float bw = bar->area.w / static_cast<float>(pages);
        m_renderer->fill_rect({x + bar->area.x + bw * static_cast<float>(m_catalog_page) + 1, y + bar->area.y + 3, bw - 2, bar->area.h - 6},
            {70, 90, 170, 200});
    }
}

void LiveHud::show_product(std::optional<size_t> item)
{
    if (item == m_product_item) return;
    m_product_item = item;
    if (!item) return;
    if (!m_product) {
        auto view = std::make_unique<ui::View>(m_renderer, m_resources);
        view->set_font(m_font, m_styles);
        view->set_language(m_language);
        std::string error;
        if (!view->load(ResourceKey{type_ids::UIScript, kUiGroup, 0x49063003, 0}, error)) {
            log::warn("Catalog description unavailable: {}", error);
            m_product_item.reset();
            return;
        }
        // No debug line, no designs to pick from, no collections yet.
        for (uint32_t id : {0x00006000u, 0x00009000u, 0x0000a000u, 0x00007000u, 0x00002000u, 0x00001000u}) show(view->find(id), false);
        view->set_custom_draw([this](const ui::Element& e, float x, float y, float w, float h) {
            // The description, wrapped down the panel, and the ratings under it.
            if (e.id == 0x00004000 && m_product_item && m_font) {
                const BuyItem& it = m_catalog[*m_product_item];
                // The game's product description style.
                ui::Font* font = m_styles->font("ProductDescText") ? m_styles->font("ProductDescText") : m_font;
                const float size = m_styles->size("ProductDescText"), lh = font->line_height(size);
                draw_wrapped(it.description, x, y, w, lh * 4, size, {5, 6, 113, 255}, false, font);
                font->draw(m_product_ratings, x, std::floor(y + lh * 4 + 6), size, {5, 6, 113, 255});
                (void)h;
                return;
            }
            // The price, in its tab under the panel: red when the family can't afford it.
            if (e.id != 0x00000002 || e.children.empty() || !m_product_item || !m_font) return;
            const BuyItem& it = m_catalog[*m_product_item];
            const ui::Element& box = *e.children.front();
            const bool affordable = !m_info.funds || *m_info.funds >= it.price;
            const std::string text = money(it.price);
            ui::Font* font = m_styles->font("ProductDescText") ? m_styles->font("ProductDescText") : m_font;
            const float size = m_styles->size("ProductDescText");
            font->draw(text, std::floor(x + box.area.x + (box.area.w - font->measure(text, size)) / 2), std::floor(y + box.area.y - 4), size,
                affordable ? ui::Color{20, 30, 110, 255} : ui::Color{200, 20, 20, 255});
        });
        m_product = std::move(view);
    }
    const BuyItem& it = m_catalog[*item];
    if (ui::Element* e = m_product->find(0x00003000)) m_product->set_text(e, it.name);
    if (ui::Element* e = m_product->find(0x00004000)) m_product->set_text(e, "");
    // "Comfort: 6  Energy: 2  + Creativity"
    std::string ratings;
    auto add = [&](std::string s) {
        if (s.empty()) return;
        if (!ratings.empty()) ratings += "   ";
        ratings += s;
    };
    for (size_t i = 0; i < it.ratings.size() && i < m_rating_names.size(); ++i) {
        if (it.ratings[i] == 0) continue;
        std::string s = m_rating_names[i];
        if (const size_t at = s.find("%d"); at != std::string::npos) s.replace(at, 2, std::to_string(it.ratings[i]));
        add(s);
    }
    // Skills: cooking, mechanical, logic, body, creativity, charisma, study ("+ Cooking", ...), then cleaning.
    for (size_t bit = 0; bit < 8; ++bit) {
        const size_t name = bit < 7 ? 7 + bit : 20;
        if ((it.skills & (1u << bit)) && name < m_rating_names.size()) add(m_rating_names[name]);
    }
    if (ui::Element* e = m_product->find(0x00005000)) m_product->set_text(e, "");
    m_product_ratings = ratings;
    // The object's picture, bigger.
    if (ui::Element* pic = m_product->find(0x00008001)) {
        std::vector<uint8_t> rgba;
        if (m_thumbnailer && m_thumbnailer(it, 128, rgba)) m_product->set_element_image(pic, 128, 128, rgba);
        else m_product->clear_image(0x00008001);
    }
}

void LiveHud::draw_product()
{
    ui::View* side = side_panel();
    if (m_mode == Mode::Live || m_options_open || !m_product_item || !m_product || !side) return;
    // Over the panel: its right edge near the catalog's, its bottom on the
    // panel's top, the price tab hanging over the panel.
    ui::Element* panel = side->root();
    ui::Element* catalog = side->find(side == m_buy.get() ? 0x898f42cd : 0xad502bbf);
    if (!panel || !catalog) return;
    const float right = m_side_x + panel->area.x + catalog->area.x + catalog->area.w + 10;
    const float x = std::max(0.0f, right - 682);
    const float y = m_side_y + panel->area.y - 194;
    m_product->draw_at(x, y);
}

} // namespace genie
