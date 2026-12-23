// The notification tray: the game's text notifications ("TNS") down the top
// right of the live mode screen. Each is built from the game's own layout
// (ui.package 0x8C354A82, "Sim Notification", "System Notification" and
// "System Dialog Notification") and spaced by its constants table
// (0xCCD02692: kTopOffset, kRightOffset, kNotificationMargin).
//
// As the game does it: a new notification goes to the top. The ones already
// showing slide down to make room for it, then it eases in from the right
// edge of the screen. When one is closed the ones below slide up into its
// place. A long message widens its bubble up to the layout's kMaxWidth and
// then grows it downwards, the icon and the bubble's tail moving down with
// the bubble's bottom edge, as in the game.

#include "app/notification_tray.h"

#include "content/image.h"
#include "content/string_table.h"
#include "core/log.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <tuple>

namespace genie {

namespace {

constexpr uint32_t kUiGroup = 0xA99D8A11;
constexpr uint32_t kImageGroup = 0x499DB772;
constexpr uint32_t kLayout = 0x8C354A82;
constexpr uint32_t kTrayConstants = 0xCCD02692;

// The layout's parts, by id, in every template.
constexpr uint32_t kPlate = 0x1000, kClose = 0x2000, kThumb = 0x3000, kBubble = 0x4000, kTail = 0x5000, kText = 0x6000,
                   kTextBox = 0x6001, kIcon = 0x7000, kButton2 = 0x8000, kButton1 = 0x9000;

// The thumbnail frame of the System layouts (button 0x3000's pictures).
constexpr uint32_t kThumbBack = 0xEF990020, kThumbOutline = 0xEF990010, kThumbGloss = 0xEF990015;

constexpr double kMakeRoomTime = 0.32; // seconds for the others to slide down before a new one comes in
constexpr double kEnterTime = 0.38;    // seconds to ease in from the screen's edge
constexpr double kSlideTime = 0.32;    // seconds to slide up (or down) into a new place
constexpr double kLeaveTime = 0.22;    // seconds to slide out and fade when closed
constexpr float kBottomRoom = 230;     // pixels kept clear at the bottom of the screen for the control panel

// Fast at first, slowing to a stop.
float ease_out(double t)
{
    const double u = 1 - std::clamp(t, 0.0, 1.0);
    return static_cast<float>(1 - u * u * u);
}

// Slow at first, then away.
float ease_in(double t)
{
    const double u = std::clamp(t, 0.0, 1.0);
    return static_cast<float>(u * u);
}

gfx::FRect frect(const ui::Rect& r) { return {r.x, r.y, r.w, r.h}; }

// The constants a layout keeps in a hidden table, as "kName=value" captions.
void read_constants(const ui::Element& e, std::unordered_map<std::string, float>& out)
{
    if (auto cap = e.get("caption")) {
        const std::string_view c = *cap;
        if (const size_t eq = c.find('='); eq != std::string_view::npos && !c.empty() && c[0] == 'k') {
            float v = 0;
            const std::string_view num = c.substr(eq + 1);
            if (std::from_chars(num.data(), num.data() + num.size(), v).ec == std::errc{}) out[std::string(c.substr(0, eq))] = v;
        }
    }
    for (const auto& child : e.children) read_constants(*child, out);
}

} // namespace

// One of the layout's three notifications, its parts placed as it places them
// (relative to the notification's top left).
struct NotificationTray::Template {
    struct Part {
        bool present = false;
        gfx::FRect area;
        uint32_t image = 0;
    };
    Part plate, close, thumb, bubble, tail, icon, text, button1, button2;
    std::string font = "BuildBuyModeBodyText";
    ui::Color color{57, 59, 125, 255};
    float gutter = 2;
    float width = 0, height = 0;
    std::string button1_caption, button2_caption;
    std::string button_font = "GenButton";
    ui::Color button_color{57, 59, 125, 255}, button_hilite{32, 231, 37, 255};
};

struct NotificationTray::Item {
    int id = 0;
    Notice notice;
    Template* layout = nullptr;
    // Its size and parts once its text is fitted.
    float w = 0, h = 0;
    float dw = 0, dh = 0; // how much wider and taller than the layout
    std::vector<std::string> lines;
    float line_height = 14, font_size = 11;
    gfx::FRect text;
    // Where it is in the stack and how it got there.
    float y = 0, from_y = 0, target_y = 0;
    double slide_start = -1;
    double enter_start = -1; // it eases in from the edge from this time
    double shown_at = -1;    // fully in (for its timeout)
    bool placed = false;     // has a place in the stack yet
    bool closing = false;
    double close_start = 0;
    std::unique_ptr<gfx::Texture> portrait;
    bool portrait_made = false;
};

NotificationTray::NotificationTray(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font,
    const ui::FontStyles* styles, uint8_t language)
    : m_renderer(renderer), m_resources(resources), m_font(font), m_styles(styles), m_language(language)
{
}

NotificationTray::~NotificationTray() = default;

double NotificationTray::now() const
{
    if (m_clock) return m_clock();
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool NotificationTray::load(std::string& error)
{
    auto read_text = [&](uint32_t instance) -> std::string {
        auto data = m_resources.read({type_ids::UIScript, kUiGroup, instance, 0}, error);
        return data ? std::string(reinterpret_cast<const char*>(data->data()), data->size()) : std::string{};
    };
    const std::string constants = read_text(kTrayConstants);
    error.clear(); // a missing constants table keeps the game's values
    const std::string layout = read_text(kLayout);
    if (layout.empty()) return false;
    return load_text(layout, constants, error);
}

bool NotificationTray::load_text(std::string_view layout_text, std::string_view constants_text, std::string& error)
{
    m_templates.clear();
    m_loaded = false;
    // The tray's spacing.
    if (!constants_text.empty()) {
        std::string ignored;
        if (auto constants = ui::Script::parse(constants_text, ignored)) {
            std::unordered_map<std::string, float> k;
            for (const auto& root : constants->roots) read_constants(*root, k);
            if (k.contains("kTopOffset")) m_top_offset = k["kTopOffset"];
            if (k.contains("kRightOffset")) m_right_offset = k["kRightOffset"];
            if (k.contains("kNotificationMargin")) m_margin = k["kNotificationMargin"];
        }
    }
    m_script = ui::Script::parse(layout_text, error);
    if (!m_script) return false;

    // Each root is one style: Sim (0xA0000000), System (0xB0000000), System Dialog (0xC0000000).
    auto table_text = [&](const ui::StringRef& ref) -> std::string {
        std::string e;
        auto data = m_resources.read(ref.table, e);
        auto table = data ? StringTable::parse(*data, e) : std::nullopt;
        return table ? table->get(ref.index, m_language).value_or("") : std::string{};
    };
    for (uint32_t root_id : {0xA0000000u, 0xB0000000u, 0xC0000000u}) {
        auto t = std::make_unique<Template>();
        const ui::Element* root = m_script->find(root_id);
        if (!root) {
            m_templates.push_back(nullptr);
            continue;
        }
        t->width = root->area.w;
        t->height = root->area.h;
        auto part = [&](uint32_t id, Template::Part& p) {
            for (const auto& c : root->children) {
                if (c->id != id) continue;
                p.present = true;
                p.area = frect(c->area);
                if (auto img = c->get_image("image")) p.image = img->instance;
                return c.get();
            }
            return static_cast<ui::Element*>(nullptr);
        };
        part(kPlate, t->plate);
        part(kClose, t->close);
        part(kThumb, t->thumb);
        part(kBubble, t->bubble);
        part(kTail, t->tail);
        part(kIcon, t->icon);
        const ui::Element* text = part(kTextBox, t->text);
        if (!text) text = part(kText, t->text);
        if (text) {
            if (auto f = text->get("font")) t->font = std::string(*f);
            if (auto c = text->get_color("forecolor")) t->color = *c;
            if (auto g = text->get_numbers("gutters"); !g.empty()) t->gutter = g[0];
        }
        for (auto [id, p, caption] : {std::tuple{kButton1, &t->button1, &t->button1_caption},
                 std::tuple{kButton2, &t->button2, &t->button2_caption}}) {
            if (const ui::Element* b = part(id, *p)) {
                if (auto ref = b->get_string_ref("captionres")) *caption = table_text(*ref);
                if (caption->empty()) *caption = std::string(b->get("caption").value_or(""));
                if (auto f = b->get("font")) t->button_font = std::string(*f);
                if (auto c = b->get_color("colorfontnormal")) t->button_color = *c;
                if (auto c = b->get_color("colorfonthilited")) t->button_hilite = *c;
            }
        }
        std::unordered_map<std::string, float> k;
        read_constants(*root, k);
        if (k.contains("kMaxWidth")) m_max_width = k["kMaxWidth"];
        m_templates.push_back(std::move(t));
    }
    m_loaded = m_templates.size() == 3 && m_templates[0] && m_templates[1];
    if (!m_loaded) error = "the notification layout is missing its Sim or System notification";
    return m_loaded;
}

NotificationTray::Template* NotificationTray::layout(Notice::Style style)
{
    const size_t i = static_cast<size_t>(style);
    if (i < m_templates.size() && m_templates[i]) return m_templates[i].get();
    return m_templates.size() > 1 ? m_templates[1].get() : nullptr;
}

std::vector<std::string> NotificationTray::wrap(const std::string& text, float width) const
{
    std::vector<std::string> lines;
    const ui::Font* font = nullptr;
    float size = 11;
    if (m_styles) {
        font = m_styles->font("BuildBuyModeBodyText");
        size = m_styles->size("BuildBuyModeBodyText", 11);
    }
    if (!font) font = m_font;
    auto measure = [&](const std::string& s) {
        // An estimate when there's no font (tests): 6 pixels a letter.
        return font ? const_cast<ui::Font*>(font)->measure(s, size) : static_cast<float>(s.size()) * 6.0f;
    };
    size_t at = 0;
    while (at <= text.size()) {
        // The game's texts end lines with a lone return (the fridge's
        // "Current Level", "Total Capacity"), others with a newline or both.
        size_t end = text.find_first_of("\r\n", at);
        if (end == std::string::npos) end = text.size();
        const std::string_view para(text.data() + at, end - at);
        std::string line;
        size_t w = 0;
        while (w < para.size()) {
            size_t we = para.find(' ', w);
            if (we == std::string_view::npos) we = para.size();
            const std::string word(para.substr(w, we - w));
            const std::string tried = line.empty() ? word : line + " " + word;
            if (!line.empty() && measure(tried) > width) {
                lines.push_back(line);
                line = word;
            } else {
                line = tried;
            }
            w = we + 1;
        }
        lines.push_back(line);
        at = end + (text.compare(end, 2, "\r\n") == 0 ? 2 : 1);
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    return lines;
}

void NotificationTray::measure(Item& item)
{
    Template& t = *item.layout;
    ui::Font* font = m_styles ? m_styles->font(t.font) : nullptr;
    if (!font) font = m_font;
    item.font_size = m_styles ? m_styles->size(t.font, 11) : 11;
    item.line_height = font ? std::max(font->line_height(item.font_size), std::round(item.font_size * 1.15f)) : 14;

    // The text's box: inside its gutters, and clear of the picture on the
    // right when a System notification has one.
    gfx::FRect box = t.text.area;
    box.x += t.gutter;
    box.y += t.gutter;
    box.w -= 2 * t.gutter;
    box.h -= 2 * t.gutter;
    const bool thumb = item.notice.style != Notice::Style::Sim && item.notice.portrait && t.thumb.present;
    if (thumb) box.w = std::max(40.0f, t.thumb.area.x - box.x);

    // Widen up to kMaxWidth until the text fits the bubble's height, then grow down.
    const float most = std::max(0.0f, m_max_width - t.width);
    item.dw = most;
    item.dh = 0;
    for (float dw = 0; dw <= most; dw += 4) {
        const auto lines = wrap(item.notice.text, box.w + dw);
        if (static_cast<float>(lines.size()) * item.line_height <= box.h + 0.5f) {
            item.dw = dw;
            break;
        }
    }
    item.lines = wrap(item.notice.text, box.w + item.dw);
    item.dh = std::max(0.0f, std::ceil(static_cast<float>(item.lines.size()) * item.line_height - box.h));
    box.w += item.dw;
    box.h += item.dh;
    item.text = box;
    item.w = t.width + item.dw;
    item.h = t.height + item.dh;
}

int NotificationTray::push(Notice notice)
{
    if (!m_loaded) return 0;
    auto item = std::make_unique<Item>();
    item->id = m_next_id++;
    item->notice = std::move(notice);
    item->layout = layout(item->notice.style);
    if (!item->layout) return 0;
    if (item->notice.style == Notice::Style::SystemDialog) {
        if (item->notice.button1.empty()) item->notice.button1 = item->layout->button1_caption;
        if (item->notice.button2.empty()) item->notice.button2 = item->layout->button2_caption;
    }
    measure(*item);
    const int id = item->id;
    m_items.insert(m_items.begin(), std::move(item));
    return id;
}

void NotificationTray::close(int id)
{
    const double t = now();
    for (auto& item : m_items) {
        if (item->id == id && !item->closing) {
            item->closing = true;
            item->close_start = t;
        }
    }
}

void NotificationTray::close_script(int script_id)
{
    if (script_id == 0) return;
    for (auto& item : m_items) {
        if (item->notice.script_id == script_id) close(item->id);
    }
}

void NotificationTray::set_script_text(int script_id, const std::string& text, bool append)
{
    if (script_id == 0) return;
    for (auto& item : m_items) {
        if (item->notice.script_id != script_id || item->closing) continue;
        item->notice.text = append ? item->notice.text + text : text;
        const float old_h = item->h;
        measure(*item);
        (void)old_h; // the stack below follows on the next step
    }
}

void NotificationTray::clear() { m_items.clear(); }

size_t NotificationTray::size() const
{
    return static_cast<size_t>(std::count_if(m_items.begin(), m_items.end(), [](const auto& i) { return !i->closing; }));
}

std::optional<NotificationTray::Choice> NotificationTray::take_choice()
{
    auto c = m_choice;
    m_choice.reset();
    return c;
}

void NotificationTray::step(double t, int width, int height)
{
    m_width = width;
    m_height = height;
    m_last_step = t;

    // Gone: slid out, or timed out (which starts it sliding out).
    for (auto& item : m_items) {
        if (!item->closing && item->notice.timeout > 0 && item->shown_at >= 0 && t - item->shown_at >= item->notice.timeout) {
            item->closing = true;
            item->close_start = t;
        }
    }
    std::erase_if(m_items, [&](const auto& i) { return i->closing && t - i->close_start >= kLeaveTime; });

    // Each one's place: the newest at the top, the rest stacked below. The
    // oldest go when the stack would run down into the control panel.
    float y = m_top_offset;
    const float bottom = std::max(m_top_offset + 1, static_cast<float>(height) - kBottomRoom);
    bool first = true;
    for (auto& item : m_items) {
        if (item->closing) continue;
        if (!first && y + item->h > bottom) {
            item->closing = true;
            item->close_start = t;
            continue;
        }
        first = false;
        if (!item->placed) {
            // A new one: it comes in once the others have made room.
            const bool others = std::any_of(m_items.begin(), m_items.end(),
                [&](const auto& o) { return o.get() != item.get() && o->placed && !o->closing; });
            item->placed = true;
            item->y = item->from_y = item->target_y = y;
            item->enter_start = t + (others ? kMakeRoomTime : 0.0);
        } else if (std::abs(item->target_y - y) > 0.01f) {
            item->from_y = item->y;
            item->target_y = y;
            item->slide_start = t;
        }
        y += item->h + m_margin;
    }

    // Move along.
    for (auto& item : m_items) {
        if (item->slide_start >= 0) {
            const double u = (t - item->slide_start) / kSlideTime;
            item->y = item->from_y + (item->target_y - item->from_y) * ease_out(u);
            if (u >= 1) item->slide_start = -1;
        }
        if (item->shown_at < 0 && item->enter_start >= 0 && t >= item->enter_start + kEnterTime) item->shown_at = t;
    }
}

std::vector<NotificationTray::Box> NotificationTray::boxes() const
{
    std::vector<Box> out;
    const double t = m_last_step;
    for (const auto& item : m_items) {
        float x = static_cast<float>(m_width) - m_right_offset - item->w;
        if (item->enter_start >= 0 && t < item->enter_start + kEnterTime) {
            // Off the screen's right edge until it eases in.
            const float off = item->w + m_right_offset;
            x += off * (1 - ease_out((t - item->enter_start) / kEnterTime));
        }
        if (item->closing) x += (item->w + m_right_offset) * ease_in((t - item->close_start) / kLeaveTime);
        out.push_back({item->id, std::floor(x), std::floor(item->y), item->w, item->h});
    }
    return out;
}

const gfx::Texture* NotificationTray::texture(uint32_t instance)
{
    if (!instance || !m_renderer) return nullptr;
    auto it = m_textures.find(instance);
    if (it == m_textures.end()) {
        std::unique_ptr<gfx::Texture> tex;
        std::string error;
        if (auto data = m_resources.read({type_ids::Image, kImageGroup, instance, 0}, error)) {
            if (auto img = decode_image(*data, error)) tex = m_renderer->create_texture(img->width, img->height, img->rgba.data());
        }
        if (!tex) log::warn("Notification picture {:08X} unavailable: {}", instance, error);
        it = m_textures.emplace(instance, std::move(tex)).first;
    }
    return it->second.get();
}

const gfx::Texture* NotificationTray::portrait_texture(Item& item)
{
    if (!item.portrait_made && item.notice.portrait && m_renderer) {
        item.portrait_made = true;
        const int w = item.notice.portrait_width, h = item.notice.portrait_height;
        if (w > 0 && h > 0 && item.notice.portrait->size() >= static_cast<size_t>(w) * h * 4) {
            item.portrait = m_renderer->create_texture(w, h, item.notice.portrait->data());
        }
    }
    return item.portrait.get();
}

void NotificationTray::draw_edge(const gfx::Texture& tex, const gfx::FRect& dst, float alpha)
{
    // Nine pieces, as the game draws its edge images: the corners at their
    // own size, the middle row and column stretched.
    const float tw = static_cast<float>(tex.width()), th = static_cast<float>(tex.height());
    const float cx = std::min(std::floor((tw - 1) / 2), std::floor(dst.w / 2));
    const float cy = std::min(std::floor((th - 1) / 2), std::floor(dst.h / 2));
    const float sx[4] = {0, cx, tw - cx, tw}, sy[4] = {0, cy, th - cy, th};
    const float dx[4] = {dst.x, dst.x + cx, dst.x + dst.w - cx, dst.x + dst.w};
    const float dy[4] = {dst.y, dst.y + cy, dst.y + dst.h - cy, dst.y + dst.h};
    const gfx::Color tint{255, 255, 255, static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255)};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const gfx::FRect s{sx[col], sy[row], sx[col + 1] - sx[col], sy[row + 1] - sy[row]};
            const gfx::FRect d{dx[col], dy[row], dx[col + 1] - dx[col], dy[row + 1] - dy[row]};
            if (s.w > 0 && s.h > 0 && d.w > 0 && d.h > 0) m_renderer->draw(tex, &s, d, tint);
        }
    }
}

void NotificationTray::draw_button(const gfx::Texture& tex, int frame, const gfx::FRect& dst, float alpha, int frames)
{
    // A button's picture is a strip of its states: disabled, normal, pressed, hover.
    const float fw = static_cast<float>(tex.width()) / static_cast<float>(frames), th = static_cast<float>(tex.height());
    const gfx::Color tint{255, 255, 255, static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255)};
    if (std::abs(dst.w - fw) < 0.5f && std::abs(dst.h - th) < 0.5f) {
        const gfx::FRect s{fw * static_cast<float>(frame), 0, fw, th};
        m_renderer->draw(tex, &s, dst, tint);
        return;
    }
    // Wider than its picture: the ends kept, the middle stretched.
    const float cap = std::min(std::floor(fw / 2) - 1, std::floor(dst.w / 2));
    const float x0 = fw * static_cast<float>(frame);
    const gfx::FRect parts_src[3] = {{x0, 0, cap, th}, {x0 + cap, 0, fw - 2 * cap, th}, {x0 + fw - cap, 0, cap, th}};
    const gfx::FRect parts_dst[3] = {
        {dst.x, dst.y, cap, dst.h}, {dst.x + cap, dst.y, dst.w - 2 * cap, dst.h}, {dst.x + dst.w - cap, dst.y, cap, dst.h}};
    for (int i = 0; i < 3; ++i) {
        if (parts_dst[i].w > 0) m_renderer->draw(tex, &parts_src[i], parts_dst[i], tint);
    }
}

namespace {

// Where a part of the layout goes in a notification `dw` wider and `dh`
// taller than the layout: past the text's middle it moves with the right
// or bottom edge; a stretching part (the plate, the bubble) grows instead.
gfx::FRect placed(const gfx::FRect& a, const gfx::FRect& text, float dw, float dh, bool stretch)
{
    const float mx = text.x + text.w / 2, my = text.y + text.h / 2;
    gfx::FRect r = a;
    if (stretch) {
        if (a.x > mx) r.x += dw;
        if (a.x + a.w > mx) r.w = a.x + a.w + dw - r.x;
        if (a.y > my) r.y += dh;
        if (a.y + a.h > my) r.h = a.y + a.h + dh - r.y;
    } else {
        if (a.x + a.w / 2 > mx) r.x += dw;
        if (a.y + a.h / 2 > my) r.y += dh;
    }
    return r;
}

} // namespace

int NotificationTray::part_at(const Item& item, float x, float y) const
{
    const Template& t = *item.layout;
    auto inside = [&](const Template::Part& p) {
        if (!p.present) return false;
        const gfx::FRect r = placed(p.area, t.text.area, item.dw, item.dh, false);
        return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
    };
    if (inside(t.close)) return 1;
    if (item.notice.style == Notice::Style::SystemDialog) {
        if (inside(t.button1)) return 2;
        if (inside(t.button2)) return 3;
    }
    // The body: the plate's drawn part, and for a Sim, the portrait above it.
    auto over = [&](const Template::Part& p, bool stretch) {
        if (!p.present) return false;
        const gfx::FRect r = placed(p.area, t.text.area, item.dw, item.dh, stretch);
        return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
    };
    if (over(t.bubble, true) || over(t.thumb, false) || over(t.icon, false)) return 4;
    // The plate is L-shaped: its tab holds the close button, its body is below the tab's top.
    if (t.plate.present) {
        const gfx::FRect r = placed(t.plate.area, t.text.area, item.dw, item.dh, true);
        const float body_top = t.bubble.present ? placed(t.bubble.area, t.text.area, item.dw, item.dh, true).y : r.y;
        if (x >= r.x && x < r.x + r.w && y >= body_top && y < r.y + r.h) return 4;
    }
    return 0;
}

void NotificationTray::draw_item(const Item& item_c, float ox, float oy, float alpha)
{
    Item& item = const_cast<Item&>(item_c);
    const Template& t = *item.layout;
    auto at = [&](const Template::Part& p, bool stretch) {
        gfx::FRect r = placed(p.area, t.text.area, item.dw, item.dh, stretch);
        r.x += ox;
        r.y += oy;
        return r;
    };
    const gfx::Color tint{255, 255, 255, static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255)};
    auto image = [&](const Template::Part& p, bool edge) {
        if (!p.present) return;
        const gfx::Texture* tex = texture(p.image);
        if (!tex) return;
        if (edge) draw_edge(*tex, at(p, true), alpha);
        else m_renderer->draw(*tex, nullptr, at(p, false), tint);
    };
    const bool hovered = item.id == m_hover_item;
    image(t.plate, true);
    image(t.icon, false);
    image(t.bubble, true);
    image(t.tail, false);

    // The picture: the speaking Sim's portrait (Sim), or the Sim it's about in its frame (System).
    if (const gfx::Texture* face = portrait_texture(item); face && t.thumb.present) {
        const gfx::FRect box = at(t.thumb, false);
        if (item.notice.style == Notice::Style::Sim) {
            // The head shot with its shadow beside it, as the game's thumb and shadow pictures.
            const gfx::Color shadow{0, 0, 0, static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 70)};
            m_renderer->draw(*face, nullptr, {box.x + 2, box.y + 2, box.w, box.h}, shadow);
            m_renderer->draw(*face, nullptr, box, tint);
        } else {
            const gfx::FRect inner{box.x + 4, box.y + 4, box.w - 8, box.h - 8};
            if (const gfx::Texture* back = texture(kThumbBack)) m_renderer->draw(*back, nullptr, inner, tint);
            m_renderer->draw(*face, nullptr, inner, tint);
            if (const gfx::Texture* outline = texture(kThumbOutline)) {
                m_renderer->draw(*outline, nullptr, {box.x + 3, box.y + 3, box.w - 6, box.h - 6}, tint);
            }
            if (const gfx::Texture* gloss = texture(kThumbGloss)) m_renderer->draw(*gloss, nullptr, inner, tint);
        }
    }

    // The message.
    ui::Font* font = m_styles ? m_styles->font(t.font) : nullptr;
    if (!font) font = m_font;
    if (font) {
        ui::Color c = t.color;
        c.a = static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * c.a);
        float ly = item.text.y + oy;
        for (const std::string& line : item.lines) {
            font->draw(line, std::floor(item.text.x + ox), std::floor(ly), item.font_size, c);
            ly += item.line_height;
        }
    }

    // The close button, and a dialog's two buttons.
    auto frame = [&](int part) {
        if (!hovered || m_hover_part != part) return 1;
        return m_pressed_item == item.id && m_pressed_part == part ? 2 : 3;
    };
    if (t.close.present) {
        if (const gfx::Texture* tex = texture(t.close.image)) draw_button(*tex, frame(1), at(t.close, false), alpha);
    }
    if (item.notice.style == Notice::Style::SystemDialog) {
        ui::Font* bfont = m_styles ? m_styles->font(t.button_font) : nullptr;
        if (!bfont) bfont = m_font;
        const float bsize = m_styles ? m_styles->size(t.button_font, 12) : 12;
        for (auto [p, caption, part] : {std::tuple{&t.button1, &item.notice.button1, 2}, std::tuple{&t.button2, &item.notice.button2, 3}}) {
            if (!p->present) continue;
            const gfx::FRect r = at(*p, false);
            if (const gfx::Texture* tex = texture(p->image)) draw_button(*tex, frame(part), r, alpha);
            if (bfont && !caption->empty()) {
                ui::Color c = frame(part) == 3 ? t.button_hilite : t.button_color;
                c.a = static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255);
                const float tw = bfont->measure(*caption, bsize), th = bfont->line_height(bsize);
                bfont->draw(*caption, std::floor(r.x + (r.w - tw) / 2), std::floor(r.y + (r.h - th) / 2), bsize, c);
            }
        }
    }
}

void NotificationTray::draw(int width, int height)
{
    if (!m_loaded || !m_renderer) return;
    step(now(), width, height);
    const auto placed_boxes = boxes();
    // Oldest first, so a newer one sliding in passes over the others.
    for (size_t i = m_items.size(); i-- > 0;) {
        const Item& item = *m_items[i];
        const Box& b = placed_boxes[i];
        float alpha = 1;
        if (item.closing) alpha = 1 - static_cast<float>(std::clamp((m_last_step - item.close_start) / kLeaveTime, 0.0, 1.0));
        draw_item(item, b.x, b.y, alpha);
    }
}

bool NotificationTray::covers(float x, float y) const
{
    const auto all = boxes();
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->closing) continue;
        if (part_at(*m_items[i], x - all[i].x, y - all[i].y) != 0) return true;
    }
    return false;
}

bool NotificationTray::mouse_move(float x, float y)
{
    m_mouse_x = x;
    m_mouse_y = y;
    m_hover_item = 0;
    m_hover_part = 0;
    if (!m_loaded) return false;
    const auto all = boxes();
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->closing) continue;
        if (const int part = part_at(*m_items[i], x - all[i].x, y - all[i].y)) {
            m_hover_item = m_items[i]->id;
            m_hover_part = part;
            return true;
        }
    }
    return false;
}

bool NotificationTray::mouse_down(float x, float y)
{
    if (!mouse_move(x, y)) return false;
    m_pressed_item = m_hover_item;
    m_pressed_part = m_hover_part;
    if (m_pressed_part >= 1 && m_pressed_part <= 3 && m_sound) m_sound(ui::View::kDefaultClickSound);
    return true;
}

bool NotificationTray::mouse_up(float x, float y)
{
    const int item = m_pressed_item, part = m_pressed_part;
    m_pressed_item = m_pressed_part = 0;
    const bool over = mouse_move(x, y);
    if (item == 0) return over;
    if (item == m_hover_item && part == m_hover_part) {
        if (part == 1) close(item);
        if (part == 2 || part == 3) {
            // A dialog's answer closes it, as the game's does.
            m_choice = Choice{item, part - 1};
            close(item);
        }
    }
    return true;
}

} // namespace genie
