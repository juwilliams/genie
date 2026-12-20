#include "app/neighborhood_hud.h"

#include "app/create_a_sim.h"
#include "app/options_pages.h"

#include "core/log.h"

#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

namespace genie {
namespace {

// The game's layouts for the neighborhood view, in ui.package.
constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kPuck = 0x49001020;
constexpr uint32_t kFamiliesBin = 0x49001004;
constexpr uint32_t kLotsBin = 0x49001003;
constexpr uint32_t kDecorations = 0x4D517180;
constexpr uint32_t kOptions = 0x49001028;
constexpr uint32_t kStory = 0x49001030;
constexpr uint32_t kLotCard = 0x49001011;
constexpr uint32_t kFamilyCard = 0x49001010;
constexpr uint32_t kLotDialog = 0x49001000;
// The game's small message box: a heading, a message (0xA0000), Yes (0xA0001) and No (0xA0002).
constexpr uint32_t kYesNoBox = 0x6CA51466;
constexpr uint32_t kBoxMessage = 0x000A0000, kBoxYes = 0x000A0001, kBoxNo = 0x000A0002;

// The game's text lists, by the group its layouts name them with.
constexpr uint32_t kNeighborhoodText = 0x7F3A262A; // Text/Neighborhood.package
constexpr uint32_t kUiText = 0x7FA7DC7C;           // Text/UIText.package

void show(ui::Element* e, bool shown)
{
    if (e) e->set("winflag_visible", shown ? "yes" : "no");
}

void enable(ui::Element* e, bool enabled)
{
    if (e) e->set("winflag_enabled", enabled ? "yes" : "no");
}

bool visible(const ui::Element* e)
{
    for (; e; e = e->parent) {
        if (!e->get_bool("winflag_visible", true)) return false;
    }
    return true;
}

// Where an element is in its layout's own coordinates (the root's top left at 0, 0).
ui::Rect layout_rect(const ui::Element* e)
{
    ui::Rect r = e->area;
    for (const ui::Element* p = e->parent; p && p->parent; p = p->parent) {
        r.x += p->area.x;
        r.y += p->area.y;
    }
    return r;
}

std::string unescape(std::string s)
{
    for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{"&amp;", "&"}, {"&quot;", "\""}, {"&apos;", "'"},
             {"&lt;", "<"}, {"&gt;", ">"}}) {
        for (size_t at; (at = s.find(from)) != std::string::npos;) s.replace(at, from.size(), to);
    }
    return s;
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

// The text lists' own line breaks are written '|'.
std::string lines_of(std::string s)
{
    std::replace(s.begin(), s.end(), '|', '\n');
    return s;
}

std::string between(const std::string& s, std::string_view open, std::string_view close, size_t from = 0)
{
    const size_t a = s.find(open, from);
    if (a == std::string::npos) return {};
    const size_t b = s.find(close, a + open.size());
    if (b == std::string::npos) return {};
    std::string v = s.substr(a + open.size(), b - a - open.size());
    if (v.starts_with("<![CDATA[") && v.ends_with("]]>")) v = v.substr(9, v.size() - 12);
    return v;
}

// The pictures the game composes for a family: its members' head shots in a
// row, overlapping a little, on a see-through background.
std::vector<uint8_t> compose_row(const std::vector<const Image*>& faces, int w, int h)
{
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0);
    if (faces.empty()) return out;
    const int n = static_cast<int>(faces.size());
    // Each face is as tall as the picture allows, and they share its width.
    const float face = std::min(static_cast<float>(h), static_cast<float>(w) / (0.72f * static_cast<float>(n - 1) + 1.0f));
    const float step = n > 1 ? (static_cast<float>(w) - face) / static_cast<float>(n - 1) : 0.0f;
    const float top = static_cast<float>(h) - face;
    for (int i = 0; i < n; ++i) {
        const Image& img = *faces[static_cast<size_t>(i)];
        const float left = n > 1 ? step * static_cast<float>(i) : (static_cast<float>(w) - face) / 2;
        // Every other face sits a little lower, as in a group photo.
        const float dy = (i % 2) ? face * 0.06f : 0.0f;
        for (int y = 0; y < h; ++y) {
            const float v = (static_cast<float>(y) - top - dy) / face;
            if (v < 0 || v >= 1) continue;
            const int sy = std::min(img.height - 1, static_cast<int>(v * static_cast<float>(img.height)));
            for (int x = 0; x < w; ++x) {
                const float u = (static_cast<float>(x) - left) / face;
                if (u < 0 || u >= 1) continue;
                const int sx = std::min(img.width - 1, static_cast<int>(u * static_cast<float>(img.width)));
                const uint8_t* s = &img.rgba[(static_cast<size_t>(sy) * img.width + sx) * 4];
                uint8_t* d = &out[(static_cast<size_t>(y) * w + x) * 4];
                const float a = s[3] / 255.0f;
                if (a <= 0) continue;
                for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>(s[c] * a + d[c] * (1 - a));
                d[3] = static_cast<uint8_t>(std::max<float>(d[3], s[3]));
            }
        }
    }
    return out;
}

} // namespace

std::vector<StoryPage> load_neighborhood_story(const std::filesystem::path& storytelling, const std::string& hood_name,
    const ResourceIndex& resources, uint8_t language)
{
    std::vector<StoryPage> pages;
    std::error_code ec;
    if (hood_name.empty() || !std::filesystem::is_directory(storytelling, ec)) return pages;
    // The game's own text for stories it ships (TextResourceId, in UIText.package).
    std::optional<StringTable> texts;
    for (const auto& p : resources.packages()) {
        if (p->path().filename() != "UIText.package") continue;
        for (const auto& e : p->entries()) {
            if (e.key.type != type_ids::TextList || e.key.instance != 0xA9) continue;
            std::string error;
            if (auto d = p->read(e, error)) texts = StringTable::parse(*d, error);
        }
    }
    std::vector<std::filesystem::path> albums;
    for (const auto& entry : std::filesystem::directory_iterator(storytelling, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.starts_with("webentry_") && entry.path().extension() == ".xml") albums.push_back(entry.path());
    }
    std::sort(albums.begin(), albums.end());
    for (const auto& path : albums) {
        std::ifstream in(path, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string xml = ss.str();
        // The neighborhood's own album: no family, no lot, its name.
        if (between(xml, "<NeighborhoodName>", "</NeighborhoodName>") != hood_name) continue;
        if (between(xml, "<FamilyId>", "</FamilyId>") != "0" || between(xml, "<Style>", "</Style>") != "Album") continue;
        for (size_t at = xml.find("<Entry>"); at != std::string::npos; at = xml.find("<Entry>", at + 7)) {
            const size_t end = xml.find("</Entry>", at);
            const std::string entry = xml.substr(at, end == std::string::npos ? std::string::npos : end - at);
            StoryPage page;
            page.snapshot = storytelling / between(entry, "<Snapshot>", "</Snapshot>");
            page.text = between(entry, "<Text>", "</Text>");
            const std::string res = between(entry, "<TextResourceId>", "</TextResourceId>");
            if (page.text.empty() && !res.empty() && texts) {
                const uint32_t id = static_cast<uint32_t>(std::stoul(res, nullptr, 16));
                if ((id >> 16) == 0xA9) page.text = lines_of(texts->get(id & 0xFFFF, language).value_or(""));
            }
            pages.push_back(std::move(page));
        }
        break;
    }
    return pages;
}

NeighborhoodHud::NeighborhoodHud(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font,
    const ui::FontStyles* styles, uint8_t language)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_font(font)
    , m_styles(styles)
    , m_language(language)
{
}

bool NeighborhoodHud::make(uint32_t instance, Layout& layout, std::string& error)
{
    layout.view = std::make_unique<ui::View>(m_renderer, m_resources);
    layout.view->set_font(m_font, m_styles);
    layout.view->set_sound_handler(m_sound);
    layout.view->set_language(m_language);
    if (!layout.view->load(ResourceKey{type_ids::UIScript, kUiGroup, instance, 0}, error)) {
        error = std::format("layout {:08X}: {}", instance, error);
        return false;
    }
    return true;
}

bool NeighborhoodHud::load(std::string& error)
{
    for (auto [instance, layout] : {std::pair{kPuck, &m_puck}, {kFamiliesBin, &m_families}, {kLotsBin, &m_lots},
             {kDecorations, &m_decorations}, {kOptions, &m_options}, {kStory, &m_story}, {kLotCard, &m_card},
             {kFamilyCard, &m_family_card}, {kLotDialog, &m_dialog}}) {
        if (!make(instance, *layout, error)) return false;
    }
    // The move-in question has no heading in the game, just the message and its buttons.
    if (make(kYesNoBox, m_confirm, error)) {
        if (ui::Element* heading = m_confirm.view->find_caption("The Sims 2")) show(heading, false);
        if (ui::Element* message = m_confirm.view->find(kBoxMessage)) {
            message->area.h += message->area.y - 16;
            message->area.y = 16;
        }
        if (const ui::Element* yes = m_confirm.view->find(kBoxYes)) m_confirm_yes_area = yes->area;
    } else {
        log::warn("Move-in message box unavailable: {}", error);
        m_confirm.view.reset();
        error.clear();
    }
    // Naming a new lot: "Choose Lot Type".
    if (!make(0x49001002, m_lot_type, error)) {
        log::warn("Lot naming box unavailable: {}", error);
        m_lot_type.view.reset();
        error.clear();
    } else if (ui::Element* box = m_lot_type.view->root()) {
        box->set("edgeimage", "yes"); // its rounded frame keeps its corners, as the game draws it
    }

    // The lot and family cards' pointer tab (element 2, a flared strip under the
    // card's lower right) hangs below the card as a separate translucent piece;
    // the cards read cleanly without it.
    show(m_card.view->find(0x00000002), false);
    show(m_family_card.view->find(0x00000002), false);

    // The puck's "Where would you like to go?" heading is for moving a family in.
    if (ui::Element* heading = m_puck.view->find_caption("Where would you like to go?")) show(heading->parent, false);
    // The layout leaves the panel buttons disabled until the game turns them
    // on; the panels they open are all here.
    for (const char* caption : {"family", "lots", "nbh cat", "welcome / story", "options"}) enable(m_puck.view->find_caption(caption), true);
    // Not there yet: the custom content browser, snapshots and video capture.
    for (const char* tip : {"Custom Content Browser", "Camera Snapshot - C", "Video Capture - V"}) {
        std::function<ui::Element*(ui::Element&)> find = [&](ui::Element& e) -> ui::Element* {
            if (unescape(std::string(e.get("tiptext").value_or(""))) == tip) return &e;
            for (auto& c : e.children) {
                if (ui::Element* f = find(*c)) return f;
            }
            return nullptr;
        };
        if (ui::Element* root = m_puck.view->root()) enable(find(*root), false);
    }

    // The bins start collapsed; their scroll bars aren't drawn (Previous and Next page instead).
    for (ui::View* v : {m_families.view.get(), m_lots.view.get(), m_decorations.view.get()}) {
        show(v->find(0x00002000), false);
        for (uint32_t id : {0x00001008u, 0x00002008u}) show(v->find(id), false);
    }
    // The Lots & Houses bin opens on its houses; the empty lots grid is behind its own button.
    show(m_lots.view->find(0x0000D000), false);
    // The story editor isn't there yet.
    enable(m_story.view->find(0x0CB23B3C), false);
    // The options panel's Back button belongs to its sub-pages.
    show(m_options.view->find(0x0000A250), false);
    m_loaded = true;
    log::info("Neighborhood panels: puck {}, families {}, lots {}, lot dialog {} elements", m_puck.view->stats().elements,
        m_families.view->stats().elements, m_lots.view->stats().elements, m_dialog.view->stats().elements);
    return true;
}

std::string NeighborhoodHud::text(uint32_t group, uint32_t instance, uint32_t index)
{
    const uint64_t key = (static_cast<uint64_t>(group) << 32) | instance;
    auto it = m_tables.find(key);
    if (it == m_tables.end()) {
        const char* file = group == kNeighborhoodText ? "Neighborhood.package" : group == kUiText ? "UIText.package" : "";
        std::optional<StringTable> table;
        for (const auto& p : m_resources.packages()) {
            if (p->path().filename() != file) continue;
            for (const auto& e : p->entries()) {
                if (e.key.type != type_ids::TextList || e.key.instance != instance) continue;
                std::string error;
                if (auto d = p->read(e, error)) table = StringTable::parse(*d, error);
            }
        }
        it = m_tables.emplace(key, std::move(table)).first;
    }
    return it->second ? it->second->get(index, m_language).value_or("") : std::string{};
}

void NeighborhoodHud::set_neighborhood(const Neighborhood& hood, const std::filesystem::path& storytelling, bool welcome)
{
    std::string error;
    auto package = DbpfPackage::open(hood.package_path, error);
    m_hood = package ? load_neighborhood_directory(*package, hood.folder() / "Characters", m_language) : NeighborhoodDirectory{};
    m_hood_name = !hood.name.empty() ? hood.name : m_hood.name;
    m_pages = load_neighborhood_story(storytelling, m_hood_name, m_resources, m_language);
    log::info("Neighborhood {}: {} households ({} in the Families bin), {} lots, {} story pages", m_hood_name,
        m_hood.households.size(), m_hood.unplaced().size(), m_hood.lots.size(), m_pages.size());
    m_lot_pictures.clear();
    m_textures.clear();
    m_sims.clear();
    m_panel = Panel::None;
    m_dialog_lot = 0;
    m_card_lot = -1;
    m_hovered_lot = -1;
    m_family_page = 0;
    m_family_selected = m_family_hovered = -1;
    m_page = 0;
    m_hood_path = hood.package_path;
    // Lots placed earlier this session are there again (before families move back onto them).
    if (auto lots = m_created_lots.find(m_hood_path); lots != m_created_lots.end()) {
        m_hood.lots.insert(m_hood.lots.end(), lots->second.begin(), lots->second.end());
    }
    m_empty_pick = -1;
    m_lot_type_open = false;
    // Families made earlier this session return to the bin.
    if (auto made = m_created.find(m_hood_path); made != m_created.end()) {
        for (const auto& [household, cards] : made->second) add_household(household, cards);
    }
    // And those moved in earlier this session are on their lots again.
    if (auto moved = m_moved_in.find(m_hood_path); moved != m_moved_in.end()) {
        for (const auto& [household, lot] : moved->second) {
            if (!m_hood.move_in(household, lot)) log::warn("Household {} can't move back onto lot {}", household, lot);
        }
    }
    m_confirm_open = false;
    m_story_open = welcome;
    if (m_story_open) fill_story();
}

void NeighborhoodHud::add_household(Household household, std::vector<SimCard> cards)
{
    for (size_t i = 0; i < cards.size() && i < household.members.size(); ++i) m_sims[household.members[i]] = std::move(cards[i]);
    m_hood.households.push_back(std::move(household));
    m_textures.erase(std::format("family:{}", m_hood.households.back().instance));
}

void NeighborhoodHud::add_created_family(const CreatedFamily& family)
{
    // A household instance and member GUIDs of its own, clear of the
    // neighborhood's (households below 0x7F00 are the playable ones).
    uint32_t instance = 1;
    for (const Household& h : m_hood.households) {
        if (h.instance < 0x7F00) instance = std::max(instance, h.instance + 1);
    }
    if (instance >= 0x7F00) {
        log::warn("No room for another family in {}", m_hood_name);
        return;
    }
    Household household;
    household.instance = instance;
    household.lot = 0; // in the Families bin
    household.funds = family.funds;
    household.name = family.name;
    std::vector<SimCard> cards;
    for (size_t i = 0; i < family.members.size(); ++i) {
        const auto& m = family.members[i];
        // GUIDs no Sim of the game's has: the top of the range, by household and member.
        household.members.push_back(0xFFF00000u | instance << 8 | static_cast<uint32_t>(i & 0xFF));
        if (m.body && m.rig) {
            MovingSim sim{{}, m.body, m.rig, m.first_name, household.members.back()};
            // Person data as the game keeps it: personality 0..1000 (2 nice,
            // 3 active, 5 playful, 6 outgoing, 7 neat), 46 the aspiration's
            // flags, 65 gender (1 female), 70 the zodiac sign (1 Aries).
            sim.person_data.assign(256, 0);
            const size_t traits[5] = {7, 6, 3, 5, 2}; // Create a Sim's order: neat, outgoing, active, playful, nice
            for (size_t t = 0; t < 5; ++t) sim.person_data[traits[t]] = static_cast<int16_t>(m.personality[t] * 100);
            sim.person_data[46] = static_cast<int16_t>(m.aspiration);
            sim.person_data[65] = m.gender == 'f' ? 1 : 0;
            sim.person_data[70] = static_cast<int16_t>(m.zodiac + 1);
            if (m.portrait.size() == 64 * 64 * 4) sim.portrait = std::make_shared<const std::vector<uint8_t>>(m.portrait);
            m_new_sims[household.members.back()] = std::move(sim);
        }
        SimCard card;
        card.first_name = m.first_name;
        card.last_name = family.name;
        if (m.portrait.size() == 64 * 64 * 4) card.portrait = Image{64, 64, m.portrait};
        cards.push_back(std::move(card));
    }
    m_created[m_hood_path].emplace_back(household, cards);
    add_household(std::move(household), std::move(cards));
    log::info("{} family joins the Families bin of {} ({} Sims, {})", family.name, m_hood_name, family.members.size(),
        money(family.funds));
    // The bin opens on the new family, picked.
    m_panel = Panel::Families;
    const auto bin = m_hood.unplaced();
    m_family_selected = static_cast<int>(bin.size()) - 1;
    const int per_page = m_families_expanded ? 4 : 2;
    m_family_page = std::max(0, m_family_selected / per_page);
    m_family_hovered = -1;
}

void NeighborhoodHud::set_hovered_lot(int32_t lot)
{
    m_hovered_lot = lot;
}

void NeighborhoodHud::set_lot_picture(int32_t lot, int width, int height, std::vector<uint8_t> rgba)
{
    m_lot_pictures[lot] = m_renderer->create_texture(width, height, rgba.data());
    if (lot == m_card_lot) m_card_lot = -1;          // refill with the picture
    if (lot == m_dialog_lot) fill_dialog();
}

const SimCard* NeighborhoodHud::sim_card(uint32_t guid)
{
    auto it = m_sims.find(guid);
    if (it == m_sims.end()) {
        std::optional<SimCard> card;
        if (auto f = m_hood.characters.find(guid); f != m_hood.characters.end()) card = load_sim_card(f->second, m_language);
        it = m_sims.emplace(guid, std::move(card)).first;
    }
    return it->second ? &*it->second : nullptr;
}

const gfx::Texture* NeighborhoodHud::texture_of(const std::vector<uint8_t>& rgba, int w, int h, std::string key)
{
    auto& t = m_textures[std::move(key)];
    if (!t) t = m_renderer->create_texture(w, h, rgba.data());
    return t.get();
}

const gfx::Texture* NeighborhoodHud::family_picture(const Household& household)
{
    const std::string key = std::format("family:{}", household.instance);
    if (auto it = m_textures.find(key); it != m_textures.end()) return it->second.get();
    std::vector<const Image*> faces;
    for (uint32_t guid : household.members) {
        if (const SimCard* c = sim_card(guid); c && c->portrait) faces.push_back(&*c->portrait);
    }
    constexpr int kW = 256, kH = 128;
    return texture_of(compose_row(faces, kW, kH), kW, kH, key);
}

std::string NeighborhoodHud::lot_size_text(const LotSummary& lot)
{
    // The game names the sizes it offers ("Medium Lot (3x3)"); others by their size.
    const std::string size = std::format("({}x{})", lot.width, lot.depth);
    for (uint32_t i = 0x0A; i <= 0x13; ++i) {
        std::string name = text(kNeighborhoodText, 0x81, i);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (name.ends_with(size)) return name;
    }
    std::string fallback = text(kNeighborhoodText, 0x81, 0x17); // "Lot Size: (%d x %d)"
    if (const size_t at = fallback.find("%d x %d"); at != std::string::npos) {
        return fallback.replace(at, 7, std::format("{} x {}", lot.width, lot.depth));
    }
    return "Lot " + size;
}

void NeighborhoodHud::fill_card()
{
    // The card over the lot under the mouse: a house's family, or "For Sale", or a community lot.
    m_card_lot = m_hovered_lot;
    const LotSummary* lot = m_hood.lot(m_hovered_lot);
    if (!lot) return;
    const Household* family = m_hood.household_on_lot(lot->id);
    ui::View& v = *m_card.view;
    show(v.find(0x0000A000), family && !lot->community());
    show(v.find(0x0000B000), !family && !lot->community());
    show(v.find(0x0000C000), lot->community());
    if (lot->community()) {
        v.set_text(v.find(0x0000C001), lot->name);
        v.set_text(v.find(0x0000C002), "");
        v.set_text(v.find(0x0000C003), lot_size_text(*lot));
        v.set_text(v.find(0x0000C005), lot->description.empty() ? text(kNeighborhoodText, 0x86, 0x15) : lot->description);
    } else if (family) {
        v.set_text(v.find(0x0000A001), family->name);
        v.set_text(v.find(0x0000A002), lot->name);
        v.set_text(v.find(0x0000A003), money(family->funds));
        v.set_text(v.find(0x0000A005), lot_size_text(*lot));
        v.set_text(v.find(0x0000A006), family->bio.empty() ? text(kNeighborhoodText, 0x84, 0x07) : family->bio);
    } else {
        v.set_text(v.find(0x0000B001), lot->name);
        v.set_text(v.find(0x0000B002), "");
        v.set_text(v.find(0x0000B003), lot_size_text(*lot));
    }
}

void NeighborhoodHud::fill_family_card(const Household& household)
{
    ui::View& v = *m_family_card.view;
    v.set_text(v.find(0x000000A1), household.name);
    v.set_text(v.find(0x000000A2), money(household.funds));
    v.set_text(v.find(0x000000A3), std::to_string(household.members.size()));
    v.set_text(v.find(0x000000A4), household.bio.empty() ? text(kNeighborhoodText, 0x84, 0x07) : household.bio);
}

void NeighborhoodHud::open_dialog(int32_t lot)
{
    m_dialog_lot = lot;
    m_dialog_info = false;
    fill_dialog();
}

void NeighborhoodHud::fill_dialog()
{
    const LotSummary* lot = m_hood.lot(m_dialog_lot);
    if (!lot) {
        m_dialog_lot = 0;
        return;
    }
    const Household* family = m_hood.household_on_lot(lot->id);
    ui::View& v = *m_dialog.view;
    const bool occupied = family && !lot->community();
    show(v.find(0x0000A000), occupied && !m_dialog_info && !family->bio.empty());
    show(v.find(0x0000B000), occupied && !m_dialog_info && family->bio.empty());
    show(v.find(0x0000C000), occupied && m_dialog_info);
    show(v.find(0x0000D000), !family && !lot->community());
    show(v.find(0x0000E000), lot->community());

    if (lot->community()) {
        v.set_text(v.find(0x0000E003), lot->name);
        v.set_text(v.find(0x0000E004), lot->description.empty() ? text(kNeighborhoodText, 0x84, 0x05) : lot->description);
        return;
    }
    if (!family) {
        v.set_text(v.find(0x0000D003), lot->name);
        show(v.find(0x0000D004), false);
        return;
    }
    // "The Goth Family" in the game's words would need its own text; the family's name is what it shows.
    for (uint32_t id : {0x0000A006u, 0x0000B006u, 0x0000C006u}) v.set_text(v.find(id), family->name);
    for (uint32_t id : {0x0000A007u, 0x0000B007u, 0x0000C007u}) v.set_text(v.find(id), lot->name);
    // Net worth needs the lot's value, which isn't worked out yet: the panel leaves it out.
    for (uint32_t id : {0x0000A008u, 0x0000B008u, 0x0000C008u}) show(v.find(id), false);
    for (uint32_t id : {0x0000A009u, 0x0000C009u}) v.set_text(v.find(id), family->bio);
    // Info: up to eight members, with their names.
    if (ui::Element* details = v.find(0x0000C100)) {
        for (size_t i = 0; i < 8; ++i) {
            ui::Element* thumb = details->find(static_cast<uint32_t>(0x0000C111 + i));
            ui::Element* button = details->find(static_cast<uint32_t>(0x0000C101 + i));
            const bool shown = i < family->members.size();
            show(thumb, shown);
            show(button, shown);
            if (!shown || !thumb || thumb->children.empty()) continue;
            if (const SimCard* c = sim_card(family->members[i]); c && c->portrait) {
                v.set_element_image(thumb->children.front().get(), c->portrait->width, c->portrait->height, c->portrait->rgba);
            }
        }
        // The first member's name under the row (the game shows the one picked).
        const SimCard* first = family->members.empty() ? nullptr : sim_card(family->members.front());
        v.set_text(details->find(0x0000C110), first ? first->first_name + " " + first->last_name : "");
        v.set_text(details->find(0x0000C120), "");
        for (auto& child : details->children) {
            if (child->get("caption") == std::optional<std::string_view>("aspiration")) show(child.get(), false);
        }
    }
}

void NeighborhoodHud::fill_story()
{
    ui::View& v = *m_story.view;
    std::string title = text(kNeighborhoodText, 0x84, 0x0E); // "Welcome to %s!"
    if (const size_t at = title.find("%s"); at != std::string::npos) title.replace(at, 2, m_hood_name);
    v.set_text(v.find(0x2D0A8E57), title.empty() ? "Welcome to " + m_hood_name + "!" : title);
    const bool any = !m_pages.empty();
    show(v.find(0x4D7407B2), !any);
    show(v.find(0x4D0A8D83), any);
    for (uint32_t id : {0x2D0A8F5Au, 0x2D0A8F55u, 0x2D0E41DCu}) show(v.find(id), m_pages.size() > 1);
    if (!any) {
        v.set_text(v.find(0xCD0A8EF7), m_hood.description);
        return;
    }
    m_page = std::min(m_page, m_pages.size() - 1);
    const StoryPage& page = m_pages[m_page];
    v.set_text(v.find(0xCD0A8EF7), page.text);
    std::string count = text(kNeighborhoodText, 0x84, 0x0D); // "%ld of %ld"
    for (size_t n : {m_page + 1, m_pages.size()}) {
        if (const size_t at = count.find("%ld"); at != std::string::npos) count.replace(at, 3, std::to_string(n));
    }
    v.set_text(v.find(0x2D0E41DC), count);
    // The snapshot fills the picture frame.
    std::ifstream in(page.snapshot, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string error;
    if (auto img = bytes.empty() ? std::nullopt : decode_image(bytes, error)) {
        v.set_element_image(v.find(0x4D0A8D83), img->width, img->height, img->rgba);
    } else {
        log::warn("Story snapshot {} unreadable: {}", page.snapshot.string(), error.empty() ? "missing" : error);
    }
}

void NeighborhoodHud::lot_clicked(int32_t lot)
{
    if (!m_loaded || modal()) return;
    if (picked_family() && m_confirm.view) open_move_in(lot);
    else if (m_hood.lot(lot)) open_dialog(lot);
}

const Household* NeighborhoodHud::picked_family() const
{
    if (m_panel != Panel::Families || m_family_selected < 0) return nullptr;
    const auto bin = m_hood.unplaced();
    return m_family_selected < static_cast<int>(bin.size()) ? bin[static_cast<size_t>(m_family_selected)] : nullptr;
}

std::vector<int32_t> NeighborhoodHud::family_lots() const
{
    std::vector<int32_t> lots;
    for (const LotSummary& lot : m_hood.lots) {
        if (!lot.community() && m_hood.household_on_lot(lot.id)) lots.push_back(lot.id);
    }
    return lots;
}

std::vector<MovingSim> NeighborhoodHud::moved_in_sims(int32_t lot) const
{
    std::vector<MovingSim> out;
    auto moved = m_moved_in.find(m_hood_path);
    if (moved == m_moved_in.end()) return out;
    for (const auto& [household, on] : moved->second) {
        if (on != lot) continue;
        for (const Household& h : m_hood.households) {
            if (h.instance != household) continue;
            for (uint32_t guid : h.members) {
                if (auto made = m_new_sims.find(guid); made != m_new_sims.end()) out.push_back(made->second);
                else if (auto f = m_hood.characters.find(guid); f != m_hood.characters.end()) out.push_back({f->second, nullptr, nullptr, {}, guid});
                else log::warn("{} family: Sim {:08X} has no character file or body to move in with", h.name, guid);
            }
        }
    }
    return out;
}

bool NeighborhoodHud::moving_in() const
{
    return m_loaded && !modal() && !m_over_ui && picked_family() != nullptr;
}

void NeighborhoodHud::open_move_in(int32_t lot)
{
    const Household* family = picked_family();
    if (!family) return;
    using MoveIn = NeighborhoodDirectory::MoveIn;
    const MoveIn check = m_hood.move_in_check(lot);
    if (check == MoveIn::NoLot) return; // the ground between lots: nothing happens
    std::string message;
    switch (check) {
    case MoveIn::Ok:
        message = text(kNeighborhoodText, 0x82, 0x05); // "Move %s family into this lot?"
        if (message.empty()) message = "Move %s family into this lot?";
        if (const size_t at = message.find("%s"); at != std::string::npos) message.replace(at, 2, family->name);
        break;
    case MoveIn::Community:
        message = text(kNeighborhoodText, 0x82, 0x03); // "Families cannot move into community lots."
        if (message.empty()) message = "Families cannot move into community lots.";
        break;
    default:
        message = text(kNeighborhoodText, 0x82, 0x04); // "This lot is already occupied."
        if (message.empty()) message = "This lot is already occupied.";
        break;
    }
    m_confirm_open = true;
    m_confirm_ask = check == MoveIn::Ok;
    m_confirm_lot = lot;
    m_confirm_family = family->instance;
    ui::View& v = *m_confirm.view;
    v.set_text(v.find(kBoxMessage), message);
    // Just OK when they can't: the one button in the middle.
    show(v.find(kBoxNo), m_confirm_ask);
    if (ui::Element* yes = v.find(kBoxYes)) {
        yes->area = m_confirm_yes_area;
        if (!m_confirm_ask) yes->area.x = std::floor((v.width() - yes->area.w) / 2);
        std::string ok = text(kUiText, 0x8E, 0x01);
        v.set_caption(kBoxYes, m_confirm_ask ? v.caption(*yes) : ok.empty() ? "OK" : ok);
    }
    lay_out();
}

void NeighborhoodHud::close_move_in()
{
    m_confirm_open = false;
    m_confirm_lot = 0;
    m_confirm_family = 0;
}

void NeighborhoodHud::draw_carried_family()
{
    const Household* family = picked_family();
    if (!family) return;
    const gfx::Texture* pic = family_picture(*family);
    if (!pic) return;
    // The family rides just above and to the right of the cursor's sparkle,
    // as the game carries its family snapshot out of the bin.
    constexpr float kW = 120, kH = 60;
    const float x = std::min(m_mouse_x + 6, static_cast<float>(m_width) - kW);
    const float y = std::max(0.0f, m_mouse_y - kH - 2);
    m_renderer->draw(*pic, nullptr, {x, y, kW, kH});
}

void NeighborhoodHud::open_panel(Panel panel)
{
    m_panel = m_panel == panel ? Panel::None : panel;
    m_family_hovered = -1;
    close_option_page();
}

void NeighborhoodHud::open_option_page(uint32_t button)
{
    const uint32_t page = options_pages::page_for_button(button);
    if (!page) return;
    auto view = std::make_unique<ui::View>(m_renderer, m_resources);
    view->set_font(m_font, m_styles);
    view->set_sound_handler(m_sound);
    view->set_language(m_language);
    view->enable_scrollbars();
    std::string error;
    if (!view->load(ResourceKey{type_ids::UIScript, kUiGroup, page, 0}, error)) {
        log::warn("Options page unavailable: {}", error);
        return;
    }
    if (m_settings) options_pages::show(*view, page, *m_settings);
    m_option_page = std::move(view);
    m_option_page_id = page;
    show(m_options.view->find(0x0000A250), true);
    lay_out();
}

void NeighborhoodHud::close_option_page()
{
    m_option_page.reset();
    m_option_page_id = 0;
    if (m_options.view) show(m_options.view->find(0x0000A250), false);
}

void NeighborhoodHud::lay_out()
{
    const float w = static_cast<float>(m_width), h = static_cast<float>(m_height);
    // The puck's bottom edge is the screen's (its layout reaches a little
    // below its root, to y = 406).
    m_puck.x = 0;
    m_puck.y = h - 406;
    // The panels open beside it, their backgrounds reaching back under the
    // puck: each panel's "aabbccdd:tl" marker goes on the puck's element
    // 0xaabbccdd, as the game attaches them.
    const ui::Element* socket = m_puck.view->find(0xaabbccdd);
    for (Layout* p : {&m_families, &m_lots, &m_decorations, &m_options}) {
        const ui::Element* plug = p->view->find_caption("aabbccdd:tl");
        if (socket && plug) {
            const ui::Rect s = layout_rect(socket), q = layout_rect(plug);
            p->x = m_puck.x + s.x - q.x;
            p->y = m_puck.y + s.y - q.y;
        } else {
            p->x = 104;
            p->y = h - p->view->height();
        }
    }
    options_pages::attach(*m_options.view, m_options.x, m_options.y, m_option_page.get(), m_page_x, m_page_y);
    // Dialogs are centred.
    m_story.x = std::floor((w - m_story.view->width()) / 2);
    m_story.y = std::floor((h - m_story.view->height()) / 2);
    m_dialog.x = std::floor((w - m_dialog.view->width()) / 2);
    m_dialog.y = std::floor((h - m_dialog.view->height()) / 2);
    if (m_confirm.view) {
        m_confirm.x = std::floor((w - m_confirm.view->width()) / 2);
        m_confirm.y = std::floor((h - m_confirm.view->height()) / 2);
        m_confirm.view->set_offset(m_confirm.x, m_confirm.y);
    }
    if (m_lot_type.view) {
        m_lot_type.x = std::floor((w - m_lot_type.view->width()) / 2);
        m_lot_type.y = std::floor((h - m_lot_type.view->height()) / 2);
        m_lot_type.view->set_offset(m_lot_type.x, m_lot_type.y);
    }
    for (Layout* l : {&m_puck, &m_families, &m_lots, &m_decorations, &m_options, &m_story, &m_dialog, &m_card, &m_family_card}) {
        l->view->set_offset(l->x, l->y);
    }
}

std::vector<NeighborhoodHud::Tile> NeighborhoodHud::family_tiles() const
{
    std::vector<Tile> tiles;
    const ui::Element* area = m_families.view->find(m_families_expanded ? 0x00002006 : 0x00001006);
    if (!area) return tiles;
    // The area as drawn: the panel's own origin plus the area's place in it.
    ui::Rect r = layout_rect(area);
    r.x += m_families.x;
    r.y += m_families.y;
    const int cols = 2, rows = m_families_expanded ? 2 : 1;
    const float tw = r.w / cols, th = r.h / rows;
    const auto families = m_hood.unplaced();
    const int per_page = cols * rows;
    for (int i = 0; i < per_page; ++i) {
        const int index = m_family_page * per_page + i;
        if (index >= static_cast<int>(families.size())) break;
        tiles.push_back({r.x + tw * static_cast<float>(i % cols), r.y + th * static_cast<float>(i / cols), tw, th, index});
    }
    return tiles;
}

void NeighborhoodHud::draw_family_browser()
{
    const auto families = m_hood.unplaced();
    for (const Tile& t : family_tiles()) {
        const Household& f = *families[static_cast<size_t>(t.index)];
        if (t.index == m_family_selected) m_renderer->fill_rect({t.x + 2, t.y + 2, t.w - 4, t.h - 4}, {255, 255, 255, 70});
        else if (t.index == m_family_hovered) m_renderer->fill_rect({t.x + 2, t.y + 2, t.w - 4, t.h - 4}, {255, 255, 255, 35});
        const float label = m_font ? m_font->line_height(11.0f) : 0.0f;
        if (const gfx::Texture* pic = family_picture(f)) {
            // The picture keeps its 2:1 shape, above the family's name.
            const float pw = t.w - 8, ph = std::min(pw / 2, t.h - label - 8);
            m_renderer->draw(*pic, nullptr, {t.x + (t.w - ph * 2) / 2, t.y + 4 + (t.h - label - 8 - ph), ph * 2, ph});
        }
        if (m_font) {
            const float tw = m_font->measure(f.name, 11.0f);
            m_font->draw(f.name, std::floor(t.x + (t.w - tw) / 2), std::floor(t.y + t.h - label - 2), 11.0f, {5, 6, 113, 255});
        }
    }
}

void NeighborhoodHud::draw(int width, int height)
{
    if (!m_loaded) return;
    m_width = width;
    m_height = height;
    lay_out();
    m_renderer->begin(width, height);

    // The open panel, then the puck over its edge.
    ui::View& fam = *m_families.view;
    show(fam.find(0x00001000), !m_families_expanded);
    show(fam.find(0x00002000), m_families_expanded);
    const size_t families = m_hood.unplaced().size();
    const int per_page = m_families_expanded ? 4 : 2;
    const int pages = std::max<int>(1, static_cast<int>((families + per_page - 1) / per_page));
    m_family_page = std::clamp(m_family_page, 0, pages - 1);
    for (uint32_t id : {0x00001004u, 0x00002004u}) enable(fam.find(id), m_family_page > 0);
    for (uint32_t id : {0x00001005u, 0x00002005u}) enable(fam.find(id), m_family_page + 1 < pages);
    enable(fam.find(0x6D13DDA1), m_family_selected >= 0);
    show(m_lots.view->find(0x0000C200), !m_empty_lots);
    show(m_lots.view->find(0x0000D200), m_empty_lots);
    show(m_lots.view->find(0x0000C000), !m_empty_lots);
    show(m_lots.view->find(0x0000D000), m_empty_lots);
    m_lots.view->set_latched(m_lots.view->find(0x0000C100), !m_empty_lots);
    m_lots.view->set_latched(m_lots.view->find(0x0000D100), m_empty_lots);
    // The empty lot carried out over the neighborhood stays down.
    for (uint32_t id = 0x0000D001; id <= 0x0000D00A; ++id) m_lots.view->set_latched(m_lots.view->find(id), static_cast<int>(id) == m_empty_pick);

    switch (m_panel) {
    case Panel::Families:
        fam.draw_at(m_families.x, m_families.y);
        draw_family_browser();
        break;
    case Panel::Lots: m_lots.view->draw_at(m_lots.x, m_lots.y); break;
    case Panel::Decorations:
        prepare_decorations();
        m_decorations.view->draw_at(m_decorations.x, m_decorations.y);
        draw_decorations();
        break;
    case Panel::Options:
        // An options page under its panel: the panel's buttons on the page's block.
        if (m_option_page) m_option_page->draw_at(m_page_x, m_page_y);
        m_options.view->draw_at(m_options.x, m_options.y);
        break;
    case Panel::None: break;
    }
    // The puck's buttons stay held down for the open panel.
    ui::View& puck = *m_puck.view;
    for (auto [caption, panel] : {std::pair{"family", Panel::Families}, {"lots", Panel::Lots}, {"nbh cat", Panel::Decorations},
             {"options", Panel::Options}}) {
        puck.set_latched(puck.find_caption(caption), m_panel == panel);
    }
    puck.set_latched(puck.find_caption("welcome / story"), m_story_open);
    puck.draw_at(m_puck.x, m_puck.y);

    // The card over the lot under the mouse, its point at the mouse.
    if (!modal() && m_hovered_lot >= 0 && m_panel != Panel::Options && !puck.covers(m_mouse_x, m_mouse_y)) {
        if (m_card_lot != m_hovered_lot) fill_card();
        if (m_hood.lot(m_hovered_lot)) {
            const float px = 417 + 58, py = 305; // the pointer's tip in the card
            m_card.x = std::clamp(m_mouse_x - px, 0.0f, std::max(0.0f, static_cast<float>(width) - m_card.view->width()));
            m_card.y = std::max(-70.0f, m_mouse_y - py - 8);
            m_card.view->draw_at(m_card.x, m_card.y);
            // The family's snapshot (or the lot's picture) in the card's frame.
            const LotSummary* lot = m_hood.lot(m_hovered_lot);
            const Household* family = m_hood.household_on_lot(m_hovered_lot);
            ui::Element* frame = nullptr;
            if (lot->community()) frame = m_card.view->find(0x0000C004);
            else if (family) frame = m_card.view->find(0x0000A007);
            else frame = m_card.view->find(0x0000B004);
            if (frame) {
                const ui::Rect r = layout_rect(frame);
                const float fx = m_card.x + r.x, fy = m_card.y + r.y;
                if (auto it = m_lot_pictures.find(m_hovered_lot); it != m_lot_pictures.end() && (!family || lot->community())) {
                    m_renderer->draw(*it->second, nullptr, {fx + 6, fy + 6, r.w - 12, r.h - 12});
                } else if (family && !lot->community()) {
                    if (const gfx::Texture* pic = family_picture(*family)) {
                        m_renderer->draw(*pic, nullptr, {fx, fy + r.h / 4, r.w, r.w / 2});
                    }
                }
            }
        }
    }

    // A family's card over the Families bin, for the family under the mouse.
    if (m_panel == Panel::Families && m_family_hovered >= 0 && !modal()) {
        const auto list = m_hood.unplaced();
        if (m_family_hovered < static_cast<int>(list.size())) {
            const Household& f = *list[static_cast<size_t>(m_family_hovered)];
            fill_family_card(f);
            const float px = 417 + 58, py = 333;
            m_family_card.x = std::clamp(m_mouse_x - px, 0.0f, std::max(0.0f, static_cast<float>(width) - m_family_card.view->width()));
            m_family_card.y = std::max(-100.0f, m_mouse_y - py - 8);
            m_family_card.view->draw_at(m_family_card.x, m_family_card.y);
            if (ui::Element* frame = m_family_card.view->find(0x000000A5)) {
                const ui::Rect r = layout_rect(frame);
                if (const gfx::Texture* pic = family_picture(f)) {
                    m_renderer->draw(*pic, nullptr, {m_family_card.x + r.x, m_family_card.y + r.y + r.h / 4, r.w, r.w / 2});
                }
            }
        }
    }

    // The family being moved in, beside the move-in cursor out over the world.
    if (moving_in()) draw_carried_family();

    if (m_lot_type_open && m_lot_type.view) {
        draw_lot_type();
    } else if (m_confirm_open && m_confirm.view) {
        // The game asks over the neighborhood without dimming it.
        m_confirm.view->draw_at(m_confirm.x, m_confirm.y);
    } else if (m_story_open) {
        // The world dims behind the story, as behind the game's dialogs.
        m_renderer->fill_rect({0, 0, static_cast<float>(width), static_cast<float>(height)}, {0, 0, 0, 90});
        m_story.view->draw_at(m_story.x, m_story.y);
    } else if (m_dialog_lot != 0) {
        m_renderer->fill_rect({0, 0, static_cast<float>(width), static_cast<float>(height)}, {0, 0, 0, 90});
        m_dialog.view->draw_at(m_dialog.x, m_dialog.y);
        // The family snapshot or the lot's picture above the dialog.
        const LotSummary* lot = m_hood.lot(m_dialog_lot);
        const Household* family = lot ? m_hood.household_on_lot(lot->id) : nullptr;
        ui::View& v = *m_dialog.view;
        if (family && !lot->community() && !m_dialog_info) {
            ui::Element* frame = v.find(family->bio.empty() ? 0x0000B005 : 0x0000A005);
            if (frame && visible(frame)) {
                const ui::Rect r = layout_rect(frame);
                if (const gfx::Texture* pic = family_picture(*family)) {
                    const float fh = r.w / 2;
                    m_renderer->draw(*pic, nullptr, {m_dialog.x + r.x, m_dialog.y + r.y + r.h - fh - 50, r.w, fh});
                }
            }
        } else if (lot && (lot->community() || !family)) {
            if (auto it = m_lot_pictures.find(lot->id); it != m_lot_pictures.end()) {
                // Over the dialog's top edge, as the game shows a lot.
                const float pw = 200, ph = 150;
                m_renderer->draw(*it->second, nullptr, {m_dialog.x + (m_dialog.view->width() - pw) / 2, m_dialog.y - ph / 2 + 30, pw, ph});
            }
        }
    }

    draw_tooltip(tooltip());
    m_renderer->flush();
}

void NeighborhoodHud::draw_tooltip(const std::string& tip)
{
    if (tip.empty() || !m_font) return;
    const float size = 12.0f, w = m_font->measure(tip, size) + 12, h = m_font->line_height(size) + 6;
    const float x = std::min(m_mouse_x + 14, static_cast<float>(m_width) - w), y = std::max(0.0f, m_mouse_y - h - 6);
    m_renderer->fill_rect({x, y, w, h}, {250, 250, 220, 235});
    m_renderer->fill_rect({x, y, w, 1}, {60, 60, 90, 255});
    m_renderer->fill_rect({x, y + h - 1, w, 1}, {60, 60, 90, 255});
    m_font->draw(tip, x + 6, y + 3, size, {20, 20, 60, 255});
}

std::string NeighborhoodHud::tooltip() const
{
    std::vector<const ui::View*> views;
    if (m_lot_type_open && m_lot_type.view) views = {m_lot_type.view.get()};
    else if (m_confirm_open && m_confirm.view) views = {m_confirm.view.get()};
    else if (m_story_open) views = {m_story.view.get()};
    else if (m_dialog_lot != 0) views = {m_dialog.view.get()};
    else {
        views = {m_puck.view.get()};
        if (m_panel == Panel::Families) views.push_back(m_families.view.get());
        if (m_panel == Panel::Lots) views.push_back(m_lots.view.get());
        if (m_panel == Panel::Decorations) {
            if (std::string tip = decoration_tip(); !tip.empty()) return tip;
            views.push_back(m_decorations.view.get());
        }
        if (m_panel == Panel::Options) views.push_back(m_options.view.get());
        if (option_page_open()) views.insert(views.begin(), m_option_page.get());
    }
    for (const ui::View* v : views) {
        if (const ui::Element* e = v->hovered()) {
            const std::string tip = unescape(std::string(e->get("tiptext").value_or("")));
            if (!tip.empty()) return tip;
        }
    }
    return {};
}

bool NeighborhoodHud::mouse_move(float x, float y)
{
    if (!m_loaded) return false;
    m_mouse_x = x;
    m_mouse_y = y;
    if (m_lot_type_open && m_lot_type.view) {
        m_lot_type.view->on_mouse_move(x, y);
        return true;
    }
    if (m_confirm_open && m_confirm.view) {
        m_confirm.view->on_mouse_move(x, y);
        return true;
    }
    if (m_story_open) {
        m_story.view->on_mouse_move(x, y);
        return true;
    }
    if (m_dialog_lot != 0) {
        m_dialog.view->on_mouse_move(x, y);
        return true;
    }
    bool over = false;
    for (Layout* l : {&m_puck, &m_families, &m_lots, &m_decorations, &m_options}) {
        const bool open = l == &m_puck || (l == &m_families && m_panel == Panel::Families) || (l == &m_lots && m_panel == Panel::Lots) ||
                          (l == &m_decorations && m_panel == Panel::Decorations) || (l == &m_options && m_panel == Panel::Options);
        if (!open) continue;
        l->view->on_mouse_move(x, y);
        over = over || l->view->covers(x, y);
    }
    if (option_page_open()) {
        m_option_page->on_mouse_move(x, y);
        over = over || m_option_page->covers(x, y);
    }
    m_family_hovered = -1;
    if (m_panel == Panel::Families) {
        for (const Tile& t : family_tiles()) {
            if (x >= t.x && y >= t.y && x < t.x + t.w && y < t.y + t.h) m_family_hovered = t.index;
        }
    }
    if (m_panel == Panel::Decorations) decorations_hover(x, y);
    m_over_ui = over;
    return over || m_pressed;
}

bool NeighborhoodHud::mouse_down(float x, float y)
{
    if (!m_loaded) return false;
    if (m_lot_type_open && m_lot_type.view) {
        m_lot_type.view->on_mouse_down(x, y);
        return m_pressed = true;
    }
    if (m_confirm_open && m_confirm.view) {
        m_confirm.view->on_mouse_down(x, y);
        return m_pressed = true;
    }
    if (m_story_open) {
        m_story.view->on_mouse_down(x, y);
        return m_pressed = true;
    }
    if (m_dialog_lot != 0) {
        m_dialog.view->on_mouse_down(x, y);
        return m_pressed = true;
    }
    bool over = false;
    for (Layout* l : {&m_puck, &m_families, &m_lots, &m_decorations, &m_options}) {
        const bool open = l == &m_puck || (l == &m_families && m_panel == Panel::Families) || (l == &m_lots && m_panel == Panel::Lots) ||
                          (l == &m_decorations && m_panel == Panel::Decorations) || (l == &m_options && m_panel == Panel::Options);
        if (!open) continue;
        l->view->on_mouse_down(x, y);
        over = over || l->view->covers(x, y);
    }
    if (option_page_open()) {
        m_option_page->on_mouse_down(x, y);
        over = over || m_option_page->covers(x, y);
    }
    m_pressed = over;
    return over;
}

bool NeighborhoodHud::mouse_up(float x, float y, Command& command, int32_t& lot)
{
    command = Command::None;
    if (!m_loaded || !m_pressed) {
        m_pressed = false;
        return false;
    }
    m_pressed = false;
    auto tip_of = [](const ui::Element* b) { return unescape(std::string(b->get("tiptext").value_or("That button"))); };

    if (m_lot_type_open && m_lot_type.view) {
        if (m_lot_type.view->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_lot_type.view->clicked()) lot_type_click(*b, command);
        }
        return true;
    }
    if (m_confirm_open && m_confirm.view) {
        if (m_confirm.view->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_confirm.view->clicked()) {
                if (b->id == kBoxYes && m_confirm_ask) {
                    const int32_t to = m_confirm_lot;
                    const uint32_t household = m_confirm_family;
                    const Household* family = picked_family();
                    const std::string name = family ? family->name : std::string();
                    if (m_hood.move_in(household, to)) {
                        m_moved_in[m_hood_path][household] = to;
                        log::info("{} family moves into lot {} of {}", name, to, m_hood_name);
                        // Out of the bin; the lot's card and dialog now show them.
                        m_family_selected = m_family_hovered = -1;
                        m_panel = Panel::None;
                        m_card_lot = -1;
                        command = Command::MoveIn;
                        lot = to;
                    }
                    close_move_in();
                } else if (b->id == kBoxYes || b->id == kBoxNo) {
                    // No (or OK): the family stays picked, to try another lot.
                    close_move_in();
                }
            }
        }
        return true;
    }
    if (m_story_open) {
        if (m_story.view->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_story.view->clicked()) {
                switch (b->id) {
                case 0xCC800571: m_story_open = false; break; // Done
                case 0x2D0A8F5A: if (m_page > 0) { --m_page; fill_story(); } break;
                case 0x2D0A8F55: if (m_page + 1 < m_pages.size()) { ++m_page; fill_story(); } break;
                default: log::info("{} isn't available yet", tip_of(b)); break;
                }
            }
        }
        return true;
    }
    if (m_dialog_lot != 0) {
        if (m_dialog.view->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_dialog.view->clicked()) {
                const std::string_view caption = b->get("caption").value_or("");
                const std::string tip = tip_of(b);
                if (tip == "Enter Lot") {
                    command = Command::EnterLot;
                    lot = m_dialog_lot;
                    m_dialog_lot = 0;
                } else if (tip == "Close") {
                    m_dialog_lot = 0;
                } else if (caption == "Info") {
                    m_dialog_info = !m_dialog_info;
                    fill_dialog();
                } else {
                    log::info("{} isn't available yet", tip);
                }
            }
        }
        return true;
    }

    bool over = false;
    for (Layout* l : {&m_puck, &m_families, &m_lots, &m_decorations, &m_options}) {
        const bool open = l == &m_puck || (l == &m_families && m_panel == Panel::Families) || (l == &m_lots && m_panel == Panel::Lots) ||
                          (l == &m_decorations && m_panel == Panel::Decorations) || (l == &m_options && m_panel == Panel::Options);
        if (open) over = over || l->view->covers(x, y);
    }
    // An options page sits over the options panel: it gets the click first.
    if (option_page_open()) {
        over = over || m_option_page->covers(x, y);
        if (m_option_page->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_option_page->clicked()) {
                if (m_settings && options_pages::click(*m_option_page, m_option_page_id, *b, *m_settings) && m_settings_changed) {
                    m_settings_changed();
                }
            }
            return true;
        }
    }
    // The puck.
    if (m_puck.view->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_puck.view->clicked()) {
            const std::string_view caption = b->get("caption").value_or("");
            const std::string tip = tip_of(b);
            if (caption == "family") open_panel(Panel::Families);
            else if (caption == "lots") open_panel(Panel::Lots);
            else if (caption == "nbh cat") open_panel(Panel::Decorations);
            else if (caption == "options") open_panel(Panel::Options);
            else if (caption == "welcome / story") {
                m_story_open = true;
                m_page = 0;
                fill_story();
            } else if (tip.starts_with("Zoom In")) command = Command::ZoomIn;
            else if (tip.starts_with("Zoom Out")) command = Command::ZoomOut;
            else if (tip == "Rotate") {
                // The puck's two rotate arrows: the right one turns the view right.
                command = layout_rect(b).x > 80 ? Command::RotateRight : Command::RotateLeft;
            } else log::info("{} isn't available yet", tip);
        }
    }
    // The Families bin.
    if (m_panel == Panel::Families) {
        bool on_tile = false;
        for (const Tile& t : family_tiles()) {
            if (x >= t.x && y >= t.y && x < t.x + t.w && y < t.y + t.h) {
                m_family_selected = m_family_selected == t.index ? -1 : t.index;
                on_tile = true;
                if (m_sound) m_sound(ui::View::kDefaultClickSound);
            }
        }
        if (!on_tile && m_families.view->on_mouse_up(x, y)) {
            if (const ui::Element* b = m_families.view->clicked()) {
                switch (b->id) {
                case 0x0000000A: command = Command::CreateFamily; break;
                case 0x00001009: m_families_expanded = true; break;
                case 0x00002009: m_families_expanded = false; break;
                case 0x00001004:
                case 0x00002004: --m_family_page; break;
                case 0x00001005:
                case 0x00002005: ++m_family_page; break;
                default: log::info("{} isn't available yet", tip_of(b)); break;
                }
            }
        }
        over = over || on_tile;
    }
    // The Lots & Houses bin.
    if (m_panel == Panel::Lots && m_lots.view->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_lots.view->clicked()) {
            switch (b->id) {
            case 0x0000C100: m_empty_lots = false; break;
            case 0x0000D100: m_empty_lots = true; break;
            default:
                if (b->id >= 0x0000D001 && b->id <= 0x0000D00A) pick_empty_lot(*b);
                else log::info("{} isn't available yet", tip_of(b));
                break;
            }
        }
    }
    if (m_panel == Panel::Decorations) decorations_mouse_up(x, y);
    if (m_panel == Panel::Options && m_options.view->on_mouse_up(x, y)) {
        if (const ui::Element* b = m_options.view->clicked()) {
            switch (b->id) {
            case 0x0000A221: command = Command::MainMenu; m_panel = Panel::None; break;
            case 0x0000A220: command = Command::Quit; break;
            case 0x0000A250: close_option_page(); break; // Back
            default:
                if (options_pages::page_for_button(b->id)) open_option_page(b->id);
                else log::info("{} isn't available yet", tip_of(b));
                break;
            }
        }
    }
    return over;
}

bool NeighborhoodHud::key_down(int keycode)
{
    if (!m_loaded) return false;
    if (keycode == SDLK_ESCAPE) {
        if (m_confirm_open) close_move_in();
        else if (m_story_open) m_story_open = false;
        else if (m_dialog_lot != 0) m_dialog_lot = 0;
        else if (picked_family()) m_family_selected = -1; // puts the family back in the bin
        else if (m_empty_pick >= 0) m_empty_pick = -1;     // and an empty lot carried
        else if (m_panel == Panel::Decorations && m_deco_tool != DecorationTool::None) pick_decoration_tool(DecorationTool::None); // and a decoration or tool
        else if (m_panel != Panel::None) m_panel = Panel::None;
        else return false;
        return true;
    }
    if (modal()) return false;
    if (decoration_key(keycode)) return true;
    switch (keycode) {
    case SDLK_F1: open_panel(Panel::Families); return true;
    case SDLK_F2: open_panel(Panel::Lots); return true;
    case SDLK_F3: open_panel(Panel::Decorations); return true;
    case SDLK_F4:
        m_story_open = true;
        m_page = 0;
        fill_story();
        return true;
    case SDLK_F5: open_panel(Panel::Options); return true;
    default: return false;
    }
}

} // namespace genie
