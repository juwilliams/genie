#pragma once

#include "content/resource_index.h"
#include "content/string_table.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_script.h"

#include <memory>
#include <optional>
#include <string>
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
    // Hides the whole view from drawing and hit testing.
    void set_visible(bool v) { m_visible = v; }
    bool visible() const { return m_visible; }
    // Mouse position in layout coordinates.
    void on_mouse_move(float x, float y);
    // Returns the id of the button released under the mouse, if any.
    std::optional<uint32_t> on_mouse_down(float x, float y);
    std::optional<uint32_t> on_mouse_up(float x, float y);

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
    std::unordered_map<ResourceKey, std::unique_ptr<gfx::Texture>, ResourceKeyHash> m_textures;
    std::unordered_map<ResourceKey, std::optional<StringTable>, ResourceKeyHash> m_tables;
    Font* m_font = nullptr;
    const FontStyles* m_styles = nullptr;
    uint8_t m_language = 1;
    const Element* m_hover = nullptr;
    const Element* m_pressed = nullptr;
    Stats m_stats;
};

} // namespace genie::ui
