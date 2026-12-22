#pragma once

#include "app/notice.h"
#include "content/resource_index.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_script.h"
#include "ui/ui_view.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

// The notifications down the top right of the screen, as the game shows
// them: the newest at the top, easing in from the right edge after the
// others have slid down to make room for it; closing one (its X, a timeout,
// or the tray being full) slides the ones below it up into the gap. All
// drawn from the game's own layout and pictures.
class NotificationTray {
public:
    NotificationTray(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
        uint8_t language);
    ~NotificationTray();

    bool load(std::string& error);
    // The same from the layout's and the constants table's text (tests).
    bool load_text(std::string_view layout, std::string_view constants, std::string& error);
    bool loaded() const { return m_loaded; }
    // Click sounds for the buttons.
    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }

    // Adds one; returns its id (for close()).
    int push(Notice notice);
    // Takes one down (it slides out to the right): by id, or every one a script put up with `script_id`.
    void close(int id);
    void close_script(int script_id);
    // New text for the ones a script put up with `script_id`, or more after theirs.
    void set_script_text(int script_id, const std::string& text, bool append);
    void clear();
    size_t size() const;

    // A SystemDialog button was clicked: the notice's id and 1 or 2, once per click.
    struct Choice {
        int id = 0;
        int button = 0;
    };
    std::optional<Choice> take_choice();

    // Draws in a `width` x `height` pixel view (the HUD's), anchored to its top right.
    void draw(int width, int height);

    // Mouse in the same pixels. Each returns true when the tray took it.
    bool mouse_move(float x, float y);
    bool mouse_down(float x, float y);
    bool mouse_up(float x, float y);
    bool covers(float x, float y) const;

    // The game's spacing: from the top and right of the screen, and between two.
    float top_offset() const { return m_top_offset; }
    float right_offset() const { return m_right_offset; }
    float margin() const { return m_margin; }

    // For tests: lays the notices out (sizes, places, animation) at time `now`, in seconds.
    void step(double now, int width, int height);
    struct Box {
        int id = 0;
        float x = 0, y = 0, w = 0, h = 0;
    };
    std::vector<Box> boxes() const;
    // A text's lines at `width` pixels with the tray's font (split at spaces and newlines).
    std::vector<std::string> wrap(const std::string& text, float width) const;

    // For tests and the clock: what time it is, in seconds (steady clock unless set).
    void set_clock(std::function<double()> clock) { m_clock = std::move(clock); }

private:
    struct Template;
    struct Item;
    Template* layout(Notice::Style style);
    void measure(Item& item);
    void draw_item(const Item& item, float x, float y, float alpha);
    void draw_edge(const gfx::Texture& tex, const gfx::FRect& dst, float alpha);
    void draw_button(const gfx::Texture& tex, int frame, const gfx::FRect& dst, float alpha, int frames = 4);
    const gfx::Texture* texture(uint32_t instance);
    const gfx::Texture* portrait_texture(Item& item);
    // What's under the mouse in an item: 0 nothing, 1 close, 2 button 1, 3 button 2, 4 the body.
    int part_at(const Item& item, float x, float y) const;
    double now() const;

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    ui::View::SoundHandler m_sound;
    std::function<double()> m_clock;
    bool m_loaded = false;
    std::optional<ui::Script> m_script;
    std::vector<std::unique_ptr<Template>> m_templates;
    std::unordered_map<uint32_t, std::unique_ptr<gfx::Texture>> m_textures;
    std::vector<std::unique_ptr<Item>> m_items; // newest first
    int m_next_id = 1;
    float m_top_offset = 8, m_right_offset = 10, m_margin = 3, m_max_width = 350;
    float m_mouse_x = -1, m_mouse_y = -1;
    int m_hover_item = 0, m_hover_part = 0, m_pressed_item = 0, m_pressed_part = 0;
    std::optional<Choice> m_choice;
    int m_width = 0, m_height = 0;
    double m_last_step = -1;
};

} // namespace genie
