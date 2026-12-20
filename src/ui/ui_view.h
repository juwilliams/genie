#pragma once

#include "content/resource_index.h"
#include "content/string_table.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_script.h"

#include <functional>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>


namespace genie::ui {

// Draws a parsed UI script with the OpenGL 2D renderer and tracks mouse hover/click.
// Every image comes from the game's own packages through the ResourceIndex.
class View {
public:
    View(gfx::Renderer2D* renderer, const ResourceIndex& resources);
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;

    bool load(const ResourceKey& script_key, std::string& error);
    // The same from a layout's text.
    bool load_text(std::string_view text, std::string& error);

    // Optional: font and style sizes for captions. Without a font, text is skipped.
    void set_font(Font* font, const FontStyles* styles) { m_font = font; m_styles = styles; }
    // Language for STR# lookups (1 = US English).
    void set_language(uint8_t language) { m_language = language; }

    // Resolves an element's caption: captionres (STR#) first, then caption.
    std::string caption(const Element& e);
    bool loaded() const { return m_script.has_value(); }

    // Size of the first root element, i.e. the layout's design resolution.
    float width() const { return m_size.w; }
    float height() const { return m_size.h; }

    Element* find(uint32_t id) { return m_script ? m_script->find(id) : nullptr; }

    void draw() { draw_at(0, 0); }
    // Draws with the layout's top-left at (x, y) in the current render coordinates.
    void draw_at(float x, float y);
    // Hit testing for a view drawn with draw_at uses the same offset.
    void set_offset(float x, float y) { m_offset_x = x; m_offset_y = y; }

    // Runtime overrides, e.g. a neighborhood thumbnail or name.
    // Override images are owned by the View and freed on replacement/destruction.
    void set_image(uint32_t element_id, int width, int height, const std::vector<uint8_t>& rgba);
    void clear_image(uint32_t element_id);
    void set_caption(uint32_t element_id, std::string text);
    // Per-element overrides, for elements that share ids.
    void set_text(const Element* e, std::string text) { m_text_overrides[e] = std::move(text); }
    void set_element_image(const Element* e, int width, int height, const std::vector<uint8_t>& rgba);
    // Back to the element's own image.
    void clear_element_image(const Element* e) { m_element_images.erase(e); }
    // A button drawn held down (the current speed, the open panel).
    void set_latched(const Element* e, bool latched);
    // Draws only part of an element's image, as a bar's fill: `from` to `to`
    // (0 to 1) across it, or up from the bottom when `vertical`.
    void set_fill(const Element* e, float from, float to, bool vertical = false) { m_fills[e] = {from, to, vertical}; }
    // Draws an element with its image swapped for another, or only a part of
    // it (the image's pixels): a motive bar shows one row of its colour strip.
    void set_image_part(const Element* e, const ResourceKey& image, const gfx::FRect& part) { m_parts[e] = {image, part}; }
    // Drawn by the caller after the element (bars, meters): called with the
    // element's box in render coordinates.
    using CustomDraw = std::function<void(const Element&, float x, float y, float w, float h)>;
    void set_custom_draw(CustomDraw draw) { m_custom_draw = std::move(draw); }
    // The first element (depth-first) whose caption is `caption`.
    Element* find_caption(std::string_view caption);
    Element* root() { return m_script && !m_script->roots.empty() ? m_script->roots.front().get() : nullptr; }
    // The button last released under the mouse (on_mouse_up's), or null.
    const Element* clicked() const { return m_clicked; }
    // The element under the mouse at the last on_mouse_move (any visible
    // element, not just buttons), for tooltips and for keeping clicks off
    // the world behind the panel.
    const Element* hovered() const { return m_hover; }
    bool covers(float x, float y) const;

    // Hides the whole view from drawing and hit testing.
    void set_visible(bool v) { m_visible = v; }
    bool visible() const { return m_visible; }
    // Mouse position in layout coordinates.
    void on_mouse_move(float x, float y);
    // Returns the id of the button released under the mouse, if any.
    // Called with a sound event when a button is pressed or released
    // (its btnclicksnd / btnupsnd, or the default click).
    using SoundHandler = std::function<void(uint32_t event)>;
    void set_sound_handler(SoundHandler handler) { m_sound = std::move(handler); }
    static constexpr uint32_t kDefaultClickSound = 0xFF4A5202;

    std::optional<uint32_t> on_mouse_down(float x, float y);
    std::optional<uint32_t> on_mouse_up(float x, float y);

    // Scrollbars (GZWinScrollbar2, the options pages' sliders): drawn from
    // their container and thumb images, dragged with the mouse. Their value
    // runs from minvalue to maxvalue less visiblerange; releasing one after a
    // drag reports it as clicked().
    // Off unless asked for: other screens page through their lists instead.
    void enable_scrollbars(bool on = true) { m_scrollbars = on; }
    static bool is_scrollbar(const Element& e);
    float scroll_value(const Element& e) const;
    void set_scroll_value(const Element* e, float value);
    // The value's place along the bar, 0..1, and back.
    float scroll_fraction(const Element& e) const;
    void set_scroll_fraction(const Element* e, float fraction);

    struct Stats {
        size_t elements = 0;
        size_t images_loaded = 0;
        size_t images_missing = 0;
    };
    Stats stats() const { return m_stats; }

private:
    const gfx::Texture* texture(const ResourceKey& key);
    const StringTable* table(const ResourceKey& key);
    void draw_text(const Element& e, const gfx::FRect& box, bool hovered);
    void draw_element(const Element& e, float ox, float oy);
    const Element* hit_test(const Element& e, float ox, float oy, float x, float y) const;
    const Element* hit_test(float x, float y) const;

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    std::optional<Script> m_script;
    Rect m_size;
    // Top-left of the first root element. Layouts are authored at an offset
    // (e.g. area=(137,85,...)), so drawing subtracts it to put the layout at 0,0.
    float m_origin_x = 0, m_origin_y = 0;
    float m_offset_x = 0, m_offset_y = 0;
    bool m_visible = true;
    std::unordered_map<uint32_t, std::unique_ptr<gfx::Texture>> m_image_overrides;
    std::unordered_map<uint32_t, std::string> m_caption_overrides;
    std::unordered_map<const Element*, std::string> m_text_overrides;
    std::unordered_map<const Element*, std::unique_ptr<gfx::Texture>> m_element_images;
    std::set<const Element*> m_latched;
    std::unordered_map<const Element*, std::tuple<float, float, bool>> m_fills;
    std::unordered_map<const Element*, std::pair<ResourceKey, gfx::FRect>> m_parts;
    CustomDraw m_custom_draw;
    SoundHandler m_sound;
    const Element* m_clicked = nullptr;
    std::unordered_map<ResourceKey, std::unique_ptr<gfx::Texture>, ResourceKeyHash> m_textures;
    std::unordered_map<ResourceKey, std::optional<StringTable>, ResourceKeyHash> m_tables;
    Font* m_font = nullptr;
    const FontStyles* m_styles = nullptr;
    uint8_t m_language = 1;
    const Element* m_hover = nullptr;
    const Element* m_pressed = nullptr;
    std::unordered_map<const Element*, float> m_scroll_values;
    bool m_scrollbars = false;
    const Element* m_dragging = nullptr; // the scrollbar held down
    Rect m_drag_rect;                    // its box on screen
    void drag_to(float x, float y);
    std::optional<Rect> screen_rect(const Element* target) const;
    void draw_scrollbar(const Element& e, const gfx::FRect& dst);
    Stats m_stats;
};

} // namespace genie::ui
