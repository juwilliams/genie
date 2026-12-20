// The Lots & Houses bin's Empty Lots, and naming a new lot.
//
// The bin's Empty Lots page has a button for each of the game's ten lot
// sizes. Picking one carries that lot out over the neighborhood (the view
// draws its footprint under the mouse); clicking it down where it can go
// opens the game's "Choose Lot Type" box (Residential or Community, and the
// lot's name), and Accept makes the lot.

#include "app/neighborhood_hud.h"

#include "core/log.h"

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cstdio>

namespace genie {

namespace {

constexpr uint32_t kFirstEmptyLot = 0x0000D001, kLastEmptyLot = 0x0000D00A; // the bin's lot size buttons
// The "Choose Lot Type" box's parts.
constexpr uint32_t kResidential = 0x00000001, kCommunity = 0x00000002, kNameField = 0x00000003;
constexpr uint32_t kAccept = 0x0000A000, kCancel = 0x0000A001;
constexpr size_t kMaxLotName = 40;

void enable_element(ui::Element* e, bool enabled)
{
    if (e) e->set("winflag_enabled", enabled ? "yes" : "no");
}

} // namespace

void NeighborhoodHud::pick_empty_lot(const ui::Element& button)
{
    if (button.id < kFirstEmptyLot || button.id > kLastEmptyLot) return;
    // Picking the lot carried puts it back.
    if (static_cast<int>(button.id) == m_empty_pick) {
        m_empty_pick = -1;
        return;
    }
    // Its size from its name, "Small Lot (3x2)".
    const std::string caption(button.get("caption").value_or(""));
    int a = 0, b = 0;
    const auto open = caption.find('(');
    if (open == std::string::npos || std::sscanf(caption.c_str() + open, "(%dx%d)", &a, &b) != 2) {
        log::warn("Empty lot button {:08X} has no size in its name \"{}\"", button.id, caption);
        return;
    }
    m_empty_pick = static_cast<int>(button.id);
    m_empty_size = {a, b};
}

std::pair<int, int> NeighborhoodHud::placing_lot() const
{
    if (!m_loaded || m_empty_pick < 0 || m_panel != Panel::Lots || !m_empty_lots) return {0, 0};
    return m_empty_size;
}

void NeighborhoodHud::lot_placed()
{
    if (!m_lot_type.view) return;
    m_lot_type_open = true;
    m_new_lot_name.clear();
    m_new_lot_community = false;
    fill_lot_type();
}

void NeighborhoodHud::close_lot_type()
{
    m_lot_type_open = false;
}

void NeighborhoodHud::add_lot(const LotSummary& lot)
{
    m_hood.lots.push_back(lot);
    m_created_lots[m_hood_path].push_back(lot);
    m_empty_pick = -1;
    log::info("{} \"{}\" joins {} ({}x{})", lot.community() ? "Community lot" : "Lot", lot.name, m_hood_name, lot.width, lot.depth);
}

bool NeighborhoodHud::lot_name_ok() const
{
    if (m_new_lot_name.find_first_not_of(' ') == std::string::npos) return false;
    // The game wants each lot's name to be its own.
    return std::none_of(m_hood.lots.begin(), m_hood.lots.end(), [&](const LotSummary& l) { return l.name == m_new_lot_name; });
}

void NeighborhoodHud::fill_lot_type()
{
    ui::View& v = *m_lot_type.view;
    v.set_latched(v.find(kResidential), !m_new_lot_community);
    v.set_latched(v.find(kCommunity), m_new_lot_community);
    enable_element(v.find(kAccept), lot_name_ok());
}

void NeighborhoodHud::draw_lot_type()
{
    ui::View& v = *m_lot_type.view;
    // The name as typed, with a blinking caret; the layout's own prompt
    // ("<Enter Lot Name>") until something is typed.
    if (ui::Element* field = v.find(kNameField)) {
        const bool caret = (SDL_GetTicks() / 500) % 2 == 0;
        if (m_new_lot_name.empty() && !caret) {
            // The layout keeps its XML escapes ("&lt;Enter Lot Name&gt;").
            std::string prompt = v.caption(*field);
            for (auto [from, to] : {std::pair{"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}}) {
                for (size_t at; (at = prompt.find(from)) != std::string::npos;) prompt.replace(at, std::char_traits<char>::length(from), to);
            }
            v.set_text(field, prompt);
        }
        else v.set_text(field, m_new_lot_name + (caret ? "|" : ""));
    }
    m_renderer->fill_rect({0, 0, static_cast<float>(m_width), static_cast<float>(m_height)}, {0, 0, 0, 90});
    v.draw_at(m_lot_type.x, m_lot_type.y);
}

void NeighborhoodHud::text_input(const char* utf8)
{
    if (!m_lot_type_open || !utf8) return;
    if (m_new_lot_name.size() + std::char_traits<char>::length(utf8) <= kMaxLotName) m_new_lot_name += utf8;
    fill_lot_type();
}

bool NeighborhoodHud::lot_type_key(int keycode, Command& command)
{
    switch (keycode) {
    case SDLK_BACKSPACE:
        // One character back, whole (UTF-8 continuation bytes go with it).
        while (!m_new_lot_name.empty() && (static_cast<unsigned char>(m_new_lot_name.back()) & 0xC0) == 0x80) m_new_lot_name.pop_back();
        if (!m_new_lot_name.empty()) m_new_lot_name.pop_back();
        fill_lot_type();
        return true;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (lot_name_ok()) {
            command = Command::CreateLot;
            close_lot_type();
        }
        return true;
    case SDLK_ESCAPE: close_lot_type(); return true;
    default: return true; // the box takes every key while it's open
    }
}

void NeighborhoodHud::lot_type_click(const ui::Element& b, Command& command)
{
    switch (b.id) {
    case kResidential: m_new_lot_community = false; break;
    case kCommunity: m_new_lot_community = true; break;
    case kAccept:
        if (lot_name_ok()) {
            command = Command::CreateLot;
            close_lot_type();
        }
        break;
    case kCancel: close_lot_type(); break;
    default: break;
    }
    if (m_lot_type_open) fill_lot_type();
}

} // namespace genie
