#include "app/pie_menu.h"

#include "content/image.h"
#include "core/log.h"
#include "ui/font.h"
#include "ui/ui_script.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <string_view>

namespace genie {

namespace {

// The button art in ui.package (images, group 0x499DB772). Each end piece
// with a ring comes as 0x98000000 | bits (normal), 0x96000000 | bits (lit),
// and the same with 0x00100000 set, a green light in the ring (lit + green
// is the button under the mouse). The body between is stretched from the
// middle piece, and closed by the round end pieces.
constexpr uint32_t kArtGroup = 0x499DB772;
constexpr uint32_t kNormal = 0x98000000, kLit = 0x96000000, kGreen = 0x00100000;
constexpr uint32_t kMiddle = 0x00010000, kEndLeft = 0x100, kEndRight = 0x200;
constexpr float kBodyHeight = 27; // rows 8..34 of the 42-high pieces
constexpr float kPieceHeight = 42, kEndWidth = 16, kSideWidth = 38, kTeeWidth = 35, kTeeHeight = 68;
constexpr float kRingRadius = 14;

struct CapArt {
    uint32_t bits;
    float width, height;
    float ring_x, ring_y; // the ring's center in the piece
    float body_top;       // first row of the body in the piece
};

const CapArt& cap_art(PieCap cap)
{
    static const CapArt art[] = {
        {0x001, kTeeWidth, kTeeHeight, 18, 47, 8},  // Top: the ring hangs below the body
        {0x002, kTeeWidth, kTeeHeight, 17, 20, 34}, // Bottom: the ring is above it
        {0x004, kSideWidth, kPieceHeight, 23, 21, 8}, // Left: the ring at the right end
        {0x008, kSideWidth, kPieceHeight, 15, 21, 8}, // Right: the ring at the left end
        {0x020, kSideWidth, kPieceHeight, 23, 26, 8}, // UpLeft: ring low on the right
        {0x010, kSideWidth, kPieceHeight, 15, 26, 8}, // UpRight: ring low on the left
        {0x080, kSideWidth, kPieceHeight, 23, 16, 8}, // DownLeft: ring high on the right
        {0x040, kSideWidth, kPieceHeight, 15, 16, 8}, // DownRight: ring high on the left
    };
    return art[static_cast<int>(cap)];
}

bool on_left(PieCap cap) { return cap == PieCap::Left || cap == PieCap::UpLeft || cap == PieCap::DownLeft; }
bool on_right(PieCap cap) { return cap == PieCap::Right || cap == PieCap::UpRight || cap == PieCap::DownRight; }

// The end piece for a button whose ring is at (dx, dy) from the head (a unit
// vector, y down): straight up and down get the T pieces, near the sides the
// level ones, and the rest the slanted ones.
PieCap cap_for(float dx, float dy)
{
    if (std::abs(dx) < 0.18f) return dy < 0 ? PieCap::Top : PieCap::Bottom;
    if (std::abs(dy) < 0.38f) return dx > 0 ? PieCap::Right : PieCap::Left;
    if (dy < 0) return dx > 0 ? PieCap::UpRight : PieCap::UpLeft;
    return dx > 0 ? PieCap::DownRight : PieCap::DownLeft;
}

PieSlot slot_for(PieCap cap, float nx, float ny, float text_w, float text_h)
{
    const CapArt& a = cap_art(cap);
    PieSlot s;
    s.cap = cap;
    s.nub_x = nx;
    s.nub_y = ny;
    s.cap_x = std::round(nx - a.ring_x);
    s.cap_y = std::round(ny - a.ring_y);
    s.y = s.cap_y + a.body_top;
    s.h = kBodyHeight;
    s.text_y = std::round(s.y + (kBodyHeight - text_h) / 2);
    if (on_right(cap)) {
        // Ring, then the caption running right; the piece's own body holds 8 pixels of it.
        s.middle = std::ceil(std::max(0.0f, text_w - 10));
        s.x = s.cap_x;
        s.w = kSideWidth + s.middle + kEndWidth;
        s.text_x = s.cap_x + 30;
    } else if (on_left(cap)) {
        s.middle = std::ceil(std::max(0.0f, text_w - 10));
        s.x = s.cap_x - s.middle - kEndWidth;
        s.w = kSideWidth + s.middle + kEndWidth;
        s.text_x = std::round(s.cap_x + 8 - text_w);
    } else {
        // Centered over the ring, the body widened evenly to both sides.
        s.middle = std::ceil(std::max(0.0f, (text_w + 10 - kTeeWidth) / 2));
        s.x = s.cap_x - s.middle - kEndWidth;
        s.w = kTeeWidth + 2 * s.middle + 2 * kEndWidth;
        s.text_x = std::round(nx - text_w / 2);
    }
    return s;
}

bool overlap(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh, float gap)
{
    return ax < bx + bw + gap && bx < ax + aw + gap && ay < by + bh + gap && by < ay + ah + gap;
}

bool slots_overlap(const PieSlot& a, const PieSlot& b)
{
    const float r = kRingRadius;
    return overlap(a.x, a.y, a.w, a.h, b.x, b.y, b.w, b.h, 1) ||
        overlap(a.nub_x - r, a.nub_y - r, 2 * r, 2 * r, b.x, b.y, b.w, b.h, 0) ||
        overlap(b.nub_x - r, b.nub_y - r, 2 * r, 2 * r, a.x, a.y, a.w, a.h, 0) ||
        overlap(a.nub_x - r, a.nub_y - r, 2 * r, 2 * r, b.nub_x - r, b.nub_y - r, 2 * r, 2 * r, 0);
}

} // namespace

std::vector<PieSlot> layout_pie(float& cx, float& cy, const std::vector<float>& text_widths, float text_height,
    float screen_w, float screen_h, float head_half)
{
    std::vector<PieSlot> slots;
    const size_t n = text_widths.size();
    if (n == 0) return slots;
    // The smallest ring the buttons fit on, from the game's item radius out.
    for (float radius = pie_constants::kItemRadius; radius < 600; radius += 2) {
        slots.clear();
        for (size_t i = 0; i < n; ++i) {
            const float angle = -1.57079633f + 6.28318531f * static_cast<float>(i) / static_cast<float>(n);
            const float dx = std::cos(angle), dy = std::sin(angle);
            slots.push_back(slot_for(cap_for(dx, dy), cx + dx * radius, cy + dy * radius, text_widths[i], text_height));
        }
        bool clear = true;
        for (size_t i = 0; i < n && clear; ++i) {
            for (size_t j = i + 1; j < n && clear; ++j) clear = !slots_overlap(slots[i], slots[j]);
        }
        if (clear) break;
    }

    // Kept on screen as a whole, head and all.
    float x0 = cx - head_half, y0 = cy - head_half, x1 = cx + head_half, y1 = cy + head_half;
    for (const PieSlot& s : slots) {
        x0 = std::min({x0, s.x, s.nub_x - kRingRadius});
        x1 = std::max({x1, s.x + s.w, s.nub_x + kRingRadius});
        y0 = std::min({y0, s.y, s.nub_y - kRingRadius});
        y1 = std::max({y1, s.y + s.h, s.nub_y + kRingRadius});
    }
    auto shift = [](float lo, float hi, float size) {
        if (hi - lo > size || lo < 0) return -lo;
        if (hi > size) return size - hi;
        return 0.0f;
    };
    const float sx = std::round(shift(x0, x1, screen_w)), sy = std::round(shift(y0, y1, screen_h));
    if (sx != 0 || sy != 0) {
        cx += sx;
        cy += sy;
        for (PieSlot& s : slots) {
            s.nub_x += sx;
            s.nub_y += sy;
            s.cap_x += sx;
            s.cap_y += sy;
            s.x += sx;
            s.y += sy;
            s.text_x += sx;
            s.text_y += sy;
        }
    }
    return slots;
}

PieNode build_pie_tree(const std::vector<std::string>& names, const std::vector<bool>& disabled)
{
    PieNode root;
    for (size_t i = 0; i < names.size(); ++i) {
        std::string_view name = names[i];
        if (!name.empty() && name.front() == '\x01') name.remove_prefix(1);
        // "Flirt.../Caress": Caress, under Flirt...
        PieNode* node = &root;
        size_t slash;
        while ((slash = name.find('/')) != std::string_view::npos) {
            const std::string_view group = name.substr(0, slash);
            name.remove_prefix(slash + 1);
            if (group.empty()) continue;
            auto it = std::find_if(node->children.begin(), node->children.end(),
                [&](const PieNode& c) { return c.label == group && (c.entry < 0 || !c.children.empty() || c.label.ends_with("...")); });
            if (it == node->children.end()) {
                node->children.push_back({std::string(group), -1, true, {}});
                it = node->children.end() - 1;
            }
            node = &*it;
        }
        const bool off = i < disabled.size() && disabled[i];
        if (name.empty()) {
            // "Give Gift.../": the group itself is the interaction.
            if (node->entry < 0) {
                node->entry = static_cast<int>(i);
                node->disabled = off;
            }
            continue;
        }
        node->children.push_back({std::string(name), static_cast<int>(i), off, {}});
    }

    // A group is dimmed when everything in it is; too many buttons spill into
    // "More...", which goes first.
    auto finish = [](auto& self, PieNode& node) -> void {
        for (PieNode& c : node.children) self(self, c);
        if (!node.children.empty()) {
            bool all_off = true;
            for (const PieNode& c : node.children) all_off = all_off && c.disabled;
            node.disabled = all_off;
        }
        if (node.children.size() > pie_constants::kMaxItems) {
            PieNode more{"More...", -1, true, {}};
            more.children.assign(std::make_move_iterator(node.children.begin() + pie_constants::kMaxItems - 1),
                std::make_move_iterator(node.children.end()));
            node.children.resize(pie_constants::kMaxItems - 1);
            self(self, more);
            // At the top of the ring, as in the game.
            node.children.insert(node.children.begin(), std::move(more));
        }
    };
    finish(finish, root);
    return root;
}

PieMenuView::PieMenuView(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, float font_size)
    : m_renderer(renderer), m_resources(resources), m_font(font), m_font_size(font_size)
{
}

PieMenuView::~PieMenuView() = default;

void PieMenuView::open(float x, float y, const std::vector<std::string>& names, const std::vector<bool>& disabled)
{
    m_root = build_pie_tree(names, disabled);
    m_path.clear();
    m_click_x = x;
    m_click_y = y;
    m_mouse_x = x;
    m_mouse_y = y;
    m_hovered = -1;
    m_open = !m_root.children.empty();
    m_screen_w = m_screen_h = 0; // laid out at the next draw, for the window's size
    m_slots.clear();
}

void PieMenuView::close()
{
    m_open = false;
    m_slots.clear();
    m_path.clear();
    m_hovered = -1;
}

const PieNode& PieMenuView::level() const
{
    const PieNode* node = &m_root;
    for (size_t i : m_path) node = &node->children[i];
    return *node;
}

void PieMenuView::relayout()
{
    const PieNode& node = level();
    std::vector<float> widths;
    for (const PieNode& c : node.children) widths.push_back(m_font ? m_font->measure(c.label, m_font_size) : 8.0f * c.label.size());
    const float th = m_font ? m_font->line_height(m_font_size) : m_font_size;
    m_cx = m_click_x;
    m_cy = m_click_y;
    m_slots = layout_pie(m_cx, m_cy, widths, th, static_cast<float>(m_screen_w), static_cast<float>(m_screen_h), m_head_half);
    m_hovered = item_at(m_mouse_x, m_mouse_y);
}

int PieMenuView::item_at(float x, float y) const
{
    for (size_t i = 0; i < m_slots.size(); ++i) {
        const PieSlot& s = m_slots[i];
        const float dx = x - s.nub_x, dy = y - s.nub_y;
        if ((x >= s.x && x < s.x + s.w && y >= s.y && y < s.y + s.h) || dx * dx + dy * dy <= kRingRadius * kRingRadius) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void PieMenuView::mouse_move(float x, float y)
{
    m_mouse_x = x;
    m_mouse_y = y;
    if (m_open) m_hovered = item_at(x, y);
}

PieMenuView::Result PieMenuView::click(float x, float y, int& entry)
{
    if (!m_open) return Result::None;
    mouse_move(x, y);
    const int i = item_at(x, y);
    if (i >= 0 && static_cast<size_t>(i) < level().children.size()) {
        const PieNode& node = level().children[static_cast<size_t>(i)];
        // Dimmed buttons can't be chosen, as in the game.
        if (node.disabled) return Result::None;
        if (node.children.empty()) {
            if (m_sound) m_sound(pie_constants::kMainButtonSound);
            entry = node.entry;
            close();
            return Result::Chose;
        }
        if (m_sound) m_sound(pie_constants::kSubmenuButtonSound);
        m_path.push_back(static_cast<size_t>(i));
        relayout();
        return Result::Submenu;
    }
    // On the head: back out of a submenu. Anywhere else closes the menu.
    const float dx = x - m_cx, dy = y - m_cy;
    if (!m_path.empty() && dx * dx + dy * dy <= m_head_half * m_head_half) return back();
    close();
    return Result::Closed;
}

PieMenuView::Result PieMenuView::back()
{
    if (!m_open) return Result::None;
    if (m_path.empty()) {
        close();
        return Result::Closed;
    }
    m_path.pop_back();
    relayout();
    return Result::Back;
}

const gfx::Texture* PieMenuView::piece(uint32_t instance, int state)
{
    const uint64_t key = (static_cast<uint64_t>(instance) << 2) | static_cast<uint64_t>(state == 2 ? 2 : 0);
    if (auto it = m_pieces.find(key); it != m_pieces.end()) return it->second.get();
    if (m_missing.count(key)) return nullptr;
    std::string error;
    std::optional<Image> image;
    if (auto data = m_resources.read({type_ids::Image, kArtGroup, instance, 0}, error)) image = decode_image(*data, error);
    if (!image) {
        log::warn("Pie menu piece {:08X} unavailable: {}", instance, error);
        m_missing[key] = true;
        return nullptr;
    }
    if (state == 2) {
        // Dimmed buttons: the normal piece in grey, as the game greys them.
        for (size_t p = 0; p + 3 < image->rgba.size(); p += 4) {
            const float l = 0.30f * image->rgba[p] + 0.59f * image->rgba[p + 1] + 0.11f * image->rgba[p + 2];
            image->rgba[p] = static_cast<uint8_t>(std::min(255.0f, l * 0.8f + 58));
            image->rgba[p + 1] = static_cast<uint8_t>(std::min(255.0f, l * 0.8f + 60));
            image->rgba[p + 2] = static_cast<uint8_t>(std::min(255.0f, l * 0.8f + 68));
        }
    }
    auto tex = m_renderer->create_texture(image->width, image->height, image->rgba.data());
    const gfx::Texture* out = tex.get();
    m_pieces[key] = std::move(tex);
    return out;
}

void PieMenuView::draw(int pw, int ph)
{
    if (!m_open) return;
    if (pw != m_screen_w || ph != m_screen_h || m_slots.size() != level().children.size()) {
        m_screen_w = pw;
        m_screen_h = ph;
        relayout();
    }
    const PieNode& node = level();
    auto put = [&](uint32_t instance, int state, float x, float y, float w, float h) {
        if (w <= 0) return;
        if (const gfx::Texture* t = piece(instance, state)) m_renderer->draw(*t, nullptr, {x, y, w, h});
    };
    auto draw_slot = [&](size_t i) {
        const PieSlot& s = m_slots[i];
        const PieNode& item = node.children[i];
        const int state = item.disabled ? 2 : static_cast<int>(i) == m_hovered ? 1 : 0;
        const uint32_t body = state == 1 ? kLit : kNormal;
        const uint32_t ring = state == 1 ? kLit | kGreen : kNormal;
        const CapArt& a = cap_art(s.cap);
        const float y = s.cap_y + a.body_top - 8; // the 42-high pieces line up with the body
        if (on_right(s.cap)) {
            put(ring | a.bits, state, s.cap_x, s.cap_y, a.width, a.height);
            put(body | kMiddle, state, s.cap_x + a.width, y, s.middle, kPieceHeight);
            put(body | kEndRight, state, s.cap_x + a.width + s.middle, y, kEndWidth, kPieceHeight);
        } else if (on_left(s.cap)) {
            put(body | kEndLeft, state, s.x, y, kEndWidth, kPieceHeight);
            put(body | kMiddle, state, s.x + kEndWidth, y, s.middle, kPieceHeight);
            put(ring | a.bits, state, s.cap_x, s.cap_y, a.width, a.height);
        } else {
            put(body | kEndLeft, state, s.x, y, kEndWidth, kPieceHeight);
            put(body | kMiddle, state, s.x + kEndWidth, y, s.middle, kPieceHeight);
            put(ring | a.bits, state, s.cap_x, s.cap_y, a.width, a.height);
            put(body | kMiddle, state, s.cap_x + a.width, y, s.middle, kPieceHeight);
            put(body | kEndRight, state, s.cap_x + a.width + s.middle, y, kEndWidth, kPieceHeight);
        }
        if (m_font) {
            using namespace pie_constants;
            const ui::Color color = state == 2 ? ui::Color{150, 152, 160, 255}
                : state == 1                   ? ui::Color{kTextHighlighted[0], kTextHighlighted[1], kTextHighlighted[2], 255}
                                               : ui::Color{kTextNormal[0], kTextNormal[1], kTextNormal[2], 255};
            m_font->draw(item.label, s.text_x, s.text_y, m_font_size, color);
        }
    };
    m_renderer->begin(pw, ph);
    for (size_t i = 0; i < m_slots.size() && i < node.children.size(); ++i) {
        if (static_cast<int>(i) != m_hovered) draw_slot(i);
    }
    if (m_hovered >= 0 && static_cast<size_t>(m_hovered) < m_slots.size() && static_cast<size_t>(m_hovered) < node.children.size()) {
        draw_slot(static_cast<size_t>(m_hovered));
    }
    m_renderer->flush();
}

} // namespace genie
