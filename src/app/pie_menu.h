#pragma once

#include "content/resource_index.h"
#include "gfx/renderer2d.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace ui {
class Font;
}

// The game's pie menu settings, from its UI script (ui.package, group
// 0xA99D8A11, instance 0x090617B7: the "Constants Table").
namespace pie_constants {
inline constexpr float kItemRadius = 68;    // the head to the buttons' rings
inline constexpr float kCancelBoundary = 30; // a click this close to the head goes back (or closes)
inline constexpr float kFontSize = 14;      // "piemenu" in FontStyle.ini: ITC Benguiat Gothic 14, bold
inline constexpr uint8_t kTextNormal[3] = {178, 193, 255};
inline constexpr uint8_t kTextHighlighted[3] = {0, 255, 0};
inline constexpr const char* kMainButtonSound = "ui_piemenu_primary";
inline constexpr const char* kSubmenuButtonSound = "ui_piemenu_secondary";
// At most this many buttons around the head; the rest go under "More...".
inline constexpr size_t kMaxItems = 12;
} // namespace pie_constants

// Which way a button's ring (the knob nearest the head) points. Each is one
// of the game's end pieces: the button sits on the opposite side of the head.
enum class PieCap { Top, Bottom, Left, Right, UpLeft, UpRight, DownLeft, DownRight };

// One laid-out button, in window pixels.
struct PieSlot {
    PieCap cap = PieCap::Top;
    float nub_x = 0, nub_y = 0;       // the ring's center
    float cap_x = 0, cap_y = 0;       // top-left of the end piece with the ring
    float x = 0, y = 0, w = 0, h = 0; // the button's body (hit area)
    float text_x = 0, text_y = 0;     // where the caption starts (top-left)
    float middle = 0;                 // width of the stretched middle (each side, for Top and Bottom)
};

// Lays out buttons with captions `text_widths` wide around (cx, cy), the first
// at the top, going clockwise, on the smallest ring (at least kItemRadius)
// where none overlap. The whole menu (with the head, `head_half` around the
// center) is then moved to fit in screen_w x screen_h, and (cx, cy) moved with it.
std::vector<PieSlot> layout_pie(float& cx, float& cy, const std::vector<float>& text_widths, float text_height,
    float screen_w, float screen_h, float head_half);

// The menu's buttons: names with "Group.../Name" go under a "Group..." button,
// and past kMaxItems the rest go under "More..." (the first button).
struct PieNode {
    std::string label;
    int entry = -1;        // the entry it chooses, -1 for a group
    bool disabled = false; // the game's check said no (every entry, for a group)
    std::vector<PieNode> children;
};
PieNode build_pie_tree(const std::vector<std::string>& names, const std::vector<bool>& disabled);

// Draws the game's pie menu from its own button art, and handles the mouse.
// Coordinates are window pixels. The Sim's head is drawn by the caller in
// head_box(), before draw().
class PieMenuView {
public:
    PieMenuView(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, float font_size);
    ~PieMenuView();
    PieMenuView(const PieMenuView&) = delete;
    PieMenuView& operator=(const PieMenuView&) = delete;

    void open(float x, float y, const std::vector<std::string>& names, const std::vector<bool>& disabled);
    void close();
    bool is_open() const { return m_open; }

    void mouse_move(float x, float y);
    enum class Result { None, Chose, Submenu, Back, Closed };
    // A left click; `entry` is set for Chose.
    Result click(float x, float y, int& entry);
    // A right click: back out of a submenu, or close.
    Result back();

    void draw(int pw, int ph);

    // Where the head goes (center and half its size) and the cursor it looks at.
    float center_x() const { return m_cx; }
    float center_y() const { return m_cy; }
    float head_half() const { return m_head_half; }
    float mouse_x() const { return m_mouse_x; }
    float mouse_y() const { return m_mouse_y; }

    using SoundHandler = std::function<void(const char* name)>;
    void set_sound_handler(SoundHandler sound) { m_sound = std::move(sound); }

private:
    struct Art; // the button pieces, normal, lit and dimmed
    const PieNode& level() const;
    void relayout();
    int item_at(float x, float y) const;
    const gfx::Texture* piece(uint32_t instance, int state);

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    float m_font_size;
    bool m_open = false;
    PieNode m_root;
    std::vector<size_t> m_path; // the submenus open, from the top
    float m_click_x = 0, m_click_y = 0;
    float m_cx = 0, m_cy = 0, m_head_half = 92;
    float m_mouse_x = 0, m_mouse_y = 0;
    int m_screen_w = 0, m_screen_h = 0;
    std::vector<PieSlot> m_slots;
    int m_hovered = -1;
    std::unordered_map<uint64_t, std::unique_ptr<gfx::Texture>> m_pieces; // by instance and state
    std::unordered_map<uint64_t, bool> m_missing;
    SoundHandler m_sound;
};

} // namespace genie
