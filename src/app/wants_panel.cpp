#include "app/wants_panel.h"

#include "content/hash.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {
namespace {

constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kImageGroup = 0x499DB772;
constexpr uint32_t kCellLayout = 0x49064901; // one want or fear
constexpr uint32_t kCardLayout = 0x49064903; // the card over the panel
// The panel's slots (layout 0x49064900): wants, then fears.
constexpr uint32_t kSlots[] = {0xa001, 0xa002, 0xa003, 0xa004, 0xb001, 0xb002, 0xb003};
// The cell's parts.
constexpr uint32_t kWantBackground = 0x2000, kFearBackground = 0x3000, kWantData = 0xa000, kBurst = 0x0a, kPrimary = 0x0b,
                   kSecondary = 0x0c, kLocked = 0x0d, kButton = 0x0e;
constexpr uint32_t kSpinWant = 0x8000, kSpinFear = 0x9000;
constexpr uint32_t kHiddenParts[] = {0x4000, 0x5000, 0x6000, 0x7000, 0x8000, 0x9000};
// The card's parts.
constexpr uint32_t kCardBurst = 0xa001, kCardPrimary = 0xa002, kCardSecondary = 0xa003, kCardName = 0xa004,
                   kCardDescription = 0xa005, kCardBox = 0xa006, kCardRule = 0xa007, kCardPadlock = 0xa008, kCardHint = 0xa009,
                   kCardBackground = 0x0001, kCardTail = 0x0002;
// The spin, as the layouts' constants have it: 30 frames a second of a
// 20-frame strip, for 1.5 seconds, from a random frame.
constexpr int kSpinFrames = 20;
constexpr double kSpinRate = 30, kSpinSeconds = 1.5, kFlashSeconds = 0.6;
constexpr float kCellW = 40, kCellH = 44;

void show(ui::Element* e, bool shown)
{
    if (e) e->set("winflag_visible", shown ? "yes" : "no");
}

// Where an element of a view drawn at (x, y) is: its parents' places added up.
gfx::FRect place(const ui::Element& e, float x, float y)
{
    float ex = e.area.x, ey = e.area.y;
    for (const ui::Element* p = e.parent; p && p->parent; p = p->parent) {
        ex += p->area.x;
        ey += p->area.y;
    }
    return {x + ex, y + ey, e.area.w, e.area.h};
}

std::string money(int64_t amount)
{
    const std::string digits = std::to_string(amount < 0 ? -amount : amount);
    std::string out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return (amount < 0 ? "-\xC2\xA7" : "\xC2\xA7") + out;
}

void replace_all(std::string& s, std::string_view from, std::string_view to)
{
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

// Lines `text` wraps to in `room` pixels, as the layouts' text boxes do.
size_t line_count(ui::Font& font, float size, std::string_view text, float room)
{
    size_t lines = 0;
    std::string_view rest = text;
    while (true) {
        const size_t nl = rest.find('\n');
        std::string_view line = rest.substr(0, nl);
        while (room > 0 && font.measure(line, size) > room) {
            size_t cut = std::string_view::npos;
            for (size_t sp = line.find(' '); sp != std::string_view::npos; sp = line.find(' ', sp + 1)) {
                if (font.measure(line.substr(0, sp), size) > room) break;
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
    return lines;
}

} // namespace

WantsPanel::WantsPanel(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
    uint8_t language)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_font(font)
    , m_styles(styles)
    , m_language(language)
{
}

bool WantsPanel::load(std::string& error)
{
    auto make = [&](uint32_t layout) -> std::unique_ptr<ui::View> {
        auto v = std::make_unique<ui::View>(m_renderer, m_resources);
        v->set_font(m_font, m_styles);
        v->set_language(m_language);
        if (!v->load(ResourceKey{type_ids::UIScript, kUiGroup, layout, 0}, error)) return nullptr;
        return v;
    };
    for (size_t i = 0; i < m_cells.size(); ++i) {
        Cell& c = m_cells[i];
        c.view = make(kCellLayout);
        if (!c.view) return false;
        for (uint32_t id : kHiddenParts) show(c.view->find(id), false);
        c.want.fear = i >= SimWants::kWants;
        show_slot(c);
    }
    m_card = make(kCardLayout);
    if (!m_card) return false;
    for (uint32_t id : {kCardBurst, kCardPrimary, kCardSecondary, kCardName, kCardDescription, kCardBox, kCardRule, kCardPadlock,
             kCardHint, kCardBackground, kCardTail}) {
        if (ui::Element* e = m_card->find(id)) m_card_layout.emplace_back(e, e->area);
    }
    std::string text_error;
    if (!m_text.load(m_resources, text_error)) log::warn("Wants and Fears panel: {}", text_error);
    return true;
}

void WantsPanel::show_slot(Cell& c)
{
    ui::View& v = *c.view;
    const auto& w = c.want;
    const bool spinning = c.spin > 0 && c.flash <= 0;
    show(v.find(kWantBackground), !w.fear);
    show(v.find(kFearBackground), w.fear);
    show(v.find(kSpinWant), spinning && !w.fear);
    show(v.find(kSpinFear), spinning && w.fear);
    show(v.find(kWantData), !w.empty && !spinning);
    if (w.empty) return;
    show(v.find(kBurst), w.power);
    show(v.find(kLocked), w.locked);
    show(v.find(kButton), true);
    // The icons, at their own size (40 x 44, and 27 x 27 for the small one).
    ui::Element* primary = v.find(kPrimary);
    if (primary) primary->area = {2, 0, kCellW, kCellH};
    show_icons(v, primary, v.find(kSecondary), w);
}

const WantsPanel::Picture* WantsPanel::picture(const std::string& key, const NeighborhoodView::HudInfo::Want& w)
{
    auto it = m_pictures.find(key);
    if (it == m_pictures.end()) {
        Picture p;
        bool ok = false;
        if (key.starts_with("sim:") && m_picture_of) ok = m_picture_of(w.sim, p.w, p.h, p.rgba);
        if (key.starts_with("model:") && m_model_picture) {
            constexpr int kSize = 44;
            ok = m_model_picture(w.object_model, kSize, p.rgba);
            p.w = p.h = kSize;
        }
        // (A Sim's head shot can come later, once it's drawn: not kept when missing.)
        if (!ok && key.starts_with("sim:")) return nullptr;
        if (!ok) p = {};
        it = m_pictures.emplace(key, std::move(p)).first;
    }
    return it->second.rgba.empty() ? nullptr : &it->second;
}

void WantsPanel::show_icon(ui::View& v, ui::Element* e, uint32_t icon, const std::string& key, const NeighborhoodView::HudInfo::Want& w)
{
    if (!e) return;
    std::string& showing = m_showing[e];
    const Picture* p = key.empty() ? nullptr : picture(key, w);
    if (p) {
        if (showing != key) v.set_element_image(e, p->w, p->h, p->rgba);
        showing = key;
        show(e, true);
        return;
    }
    // Back to an icon: the picture's override goes.
    if (!showing.empty()) v.clear_element_image(e);
    showing.clear();
    if (icon) e->set("image", std::format("{{{:08x},{:08x}}}", kImageGroup, icon));
    show(e, icon != 0);
}

void WantsPanel::show_icons(ui::View& v, ui::Element* primary, ui::Element* secondary, const NeighborhoodView::HudInfo::Want& w)
{
    // The Sim it's about: by its head shot, big where the want has no icon
    // of its own, else small beside the icon. An object it's about, where
    // the want has no icon: its catalog picture.
    const std::string sim = w.sim.empty() ? std::string() : "sim:" + w.sim.generic_string();
    const std::string model = w.object_model.empty() ? std::string() : "model:" + w.object_model;
    std::string big, small;
    if (!w.primary_icon) big = !sim.empty() ? sim : model;
    else small = sim;
    show_icon(v, primary, w.primary_icon, big, w);
    show_icon(v, secondary, w.secondary_icon, small, w);
}

void WantsPanel::update(const std::vector<NeighborhoodView::HudInfo::Want>& wants, uint32_t owner, bool female)
{
    m_female = female;
    const bool other_sim = owner != m_owner;
    m_owner = owner;
    bool came_true = false;
    for (size_t i = 0; i < m_cells.size(); ++i) {
        Cell& c = m_cells[i];
        NeighborhoodView::HudInfo::Want w;
        w.fear = i >= SimWants::kWants;
        if (i < wants.size()) w = wants[i];
        if (other_sim || !c.known) {
            // Another Sim's panel: shown as it is.
            c.spin = c.flash = 0;
        } else if (w.serial != c.want.serial) {
            // The slot turned over: it spins to its new want, after a flash
            // when the last one came true.
            c.flash = w.fulfilled ? kFlashSeconds : 0;
            c.spin = w.empty ? 0 : kSpinSeconds;
            c.spun = 0;
            c.frame = std::uniform_int_distribution<int>(0, kSpinFrames - 1)(m_rng);
            came_true |= w.fulfilled;
        }
        c.want = std::move(w);
        c.known = true;
        show_slot(c);
    }
    if (came_true && m_sound) m_sound(instance_hash("ui_wf_meterglow"));
}

void WantsPanel::draw(ui::View& layout, float x, float y)
{
    const auto now = std::chrono::steady_clock::now();
    const double dt = m_last.time_since_epoch().count() == 0 ? 0.0 : std::min(0.1, std::chrono::duration<double>(now - m_last).count());
    m_last = now;
    m_panel_x = x;
    m_panel_y = y;
    bool spinning = false;
    for (size_t i = 0; i < m_cells.size(); ++i) {
        Cell& c = m_cells[i];
        const ui::Element* slot = layout.find(kSlots[i]);
        if (!slot) continue;
        c.box = place(*slot, x, y);
        // The flash, then the spin.
        if (c.flash > 0) {
            c.flash -= dt;
            if (c.flash <= 0) show_slot(c);
        } else if (c.spin > 0) {
            c.spin -= dt;
            c.spun += dt;
            if (c.spin <= 0) {
                if (m_sound) m_sound(instance_hash("ui_wf_slotmachine_stop"));
                show_slot(c);
            } else {
                const int frame = (c.frame + static_cast<int>(c.spun * kSpinRate)) % kSpinFrames;
                if (ui::Element* e = c.view->find(c.want.fear ? kSpinFear : kSpinWant)) {
                    c.view->set_image_part(e, ResourceKey{type_ids::Image, kImageGroup, c.want.fear ? 0x000b3001u : 0x000b3000u, 0},
                        {static_cast<float>(frame) * kCellW, 0, kCellW, kCellH});
                }
                spinning = true;
            }
        }
        c.view->set_offset(c.box.x, c.box.y);
        c.view->draw_at(c.box.x, c.box.y);
        if (c.flash > 0) {
            const float a = static_cast<float>(std::clamp(c.flash / kFlashSeconds, 0.0, 1.0));
            m_renderer->fill_rect({c.box.x, c.box.y, kCellW, kCellH}, {255, 255, 255, static_cast<uint8_t>(220 * a)});
        }
    }
    // The slot machine's whirr while anything spins.
    if (spinning && !m_loop_voice && m_loop_start) m_loop_voice = m_loop_start(instance_hash("ui_wf_slotmachine_lp"));
    if (!spinning) hide();
}

void WantsPanel::hide()
{
    if (m_loop_voice && m_loop_stop) m_loop_stop(m_loop_voice);
    m_loop_voice = 0;
}

void WantsPanel::mouse_move(float x, float y)
{
    m_mouse_x = x;
    m_mouse_y = y;
    m_hover = -1;
    for (size_t i = 0; i < m_cells.size(); ++i) {
        Cell& c = m_cells[i];
        c.view->on_mouse_move(x, y);
        const gfx::FRect& b = c.box;
        if (x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h) m_hover = static_cast<int>(i);
    }
}

std::optional<std::pair<bool, size_t>> WantsPanel::slot_at(float x, float y) const
{
    for (size_t i = 0; i < m_cells.size(); ++i) {
        const gfx::FRect& b = m_cells[i].box;
        if (x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h) {
            return std::pair{i >= SimWants::kWants, i >= SimWants::kWants ? i - SimWants::kWants : i};
        }
    }
    return std::nullopt;
}

std::string WantsPanel::text_for(const NeighborhoodView::HudInfo::Want& w, bool description) const
{
    std::string s;
    if (description) {
        s = m_text.get(w.string_set, 3, m_language);
    } else {
        s = m_text.get(w.string_set, m_female ? 1 : 0, m_language);
        if (s.empty()) s = m_text.get(w.string_set, 2, m_language);
        if (s.empty()) s = w.name;
    }
    // The want's words: whom, what and how much it's about.
    const std::string who = !w.sim.empty() && m_name_of ? m_name_of(w.sim) : std::string();
    replace_all(s, "$Neighbor", who.empty() ? "a Sim" : who);
    if (w.category) {
        replace_all(s, "$ObjectTypePlural", m_text.get(w.category, 1, m_language));
        replace_all(s, "$ObjectTypeName", m_text.get(w.category, 0, m_language));
        replace_all(s, "$ObjectType", m_text.get(w.category, 0, m_language));
    }
    replace_all(s, "$Money", money(w.number));
    replace_all(s, "$Value", money(w.number));
    replace_all(s, "$Level", std::to_string(w.number));
    replace_all(s, "$Skill", w.object);
    replace_all(s, "$CareerTrack", w.object);
    replace_all(s, "$ObjectName", w.object.empty() ? std::string("it") : w.object);
    replace_all(s, "$Object", w.object.empty() ? std::string("it") : w.object);
    replace_all(s, "$Interaction", "");
    if (!description) s += std::format("\n({}{})", w.points >= 0 ? "+" : "-", money(std::abs(w.points)).substr(2));
    return s;
}

void WantsPanel::draw_card(int width, int height)
{
    if (!m_card || m_hover < 0) return;
    const Cell& c = m_cells[static_cast<size_t>(m_hover)];
    if (c.want.empty || c.spin > 0 || c.flash > 0) return;
    ui::View& v = *m_card;
    for (auto& [e, area] : m_card_layout) e->area = area;
    // The name and points, the description, the icons as the cell has them.
    const std::string name = text_for(c.want, false), description = text_for(c.want, true);
    if (ui::Element* e = v.find(kCardName)) v.set_text(e, name);
    if (ui::Element* e = v.find(kCardDescription)) v.set_text(e, description);
    show(v.find(kCardBurst), c.want.power);
    show_icons(v, v.find(kCardPrimary), v.find(kCardSecondary), c.want);
    // The card grows with its description, pushing the hint down.
    float grow = 0;
    if (ui::Element* d = v.find(kCardDescription); d && m_font) {
        const std::string_view style = d->get("font").value_or("");
        ui::Font* font = m_styles && m_styles->font(style) ? m_styles->font(style) : m_font;
        const float size = m_styles ? m_styles->size(style, 12.0f) : 12.0f;
        const float needed = static_cast<float>(line_count(*font, size, description, d->area.w)) * font->line_height(size) + 4;
        grow = std::max(0.0f, needed - d->area.h);
        d->area.h += grow;
    }
    for (uint32_t id : {kCardRule, kCardPadlock, kCardHint, kCardTail}) {
        if (ui::Element* e = v.find(id)) e->area.y += grow;
    }
    for (uint32_t id : {kCardBox, kCardBackground}) {
        if (ui::Element* e = v.find(id)) e->area.h += grow;
    }
    // Over the panel, its tail pointing down at it.
    const float w = v.width(), h = v.height() + grow;
    float x = m_panel_x + 88 - w / 2, y = m_panel_y + 9 - h;
    x = std::clamp(x, 0.0f, std::max(0.0f, static_cast<float>(width) - w));
    y = std::clamp(y, 0.0f, std::max(0.0f, static_cast<float>(height) - h));
    v.draw_at(x, y);
}

} // namespace genie
