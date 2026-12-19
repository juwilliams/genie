#pragma once

#include "content/neighborhood.h"
#include "content/resource_index.h"
#include "app/menu_screens.h"
#include "ui/ui_view.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace genie {

// The main menu's neighborhood picker: three icon layouts placed inside the
// menu's thumbnail strip, with previous/next paging.
class NeighborhoodChooser {
public:
    NeighborhoodChooser(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles);

    // Attaches to a loaded main menu view and shows `hoods` (already filtered).
    bool attach(ui::View& menu, std::vector<Neighborhood> hoods, std::string& error);

    // Plays the tiles' preview videos.
    void update(double dt);
    // Where the menu is drawn (its root's top left, in logical units).
    void set_origin(float x, float y);
    void draw();
    void on_mouse_move(float x, float y);
    void on_mouse_down(float x, float y);
    // Returns the neighborhood whose icon was clicked.
    const Neighborhood* on_mouse_up(float x, float y);
    // Handles the menu's own previous/next buttons. Returns true if consumed.
    bool on_menu_button(uint32_t id);

    size_t count() const { return m_hoods.size(); }
    size_t page() const { return m_page; }
    size_t page_count() const;

    static constexpr uint32_t kThumbsRectId = 0x1006;
    static constexpr uint32_t kPrevButtonId = 0x1004;
    static constexpr uint32_t kNextButtonId = 0x1005;

private:
    static constexpr size_t kIcons = 3;
    static constexpr uint32_t kIconThumbnailId = 0xA1;
    static constexpr uint32_t kIconButtonId = 0xA2;
    static constexpr uint32_t kIconNameId = 0xA5;

    void refresh();
    // Each tile's preview video (<prefix>_Neighborhood.reia), over its still picture.
    std::array<std::unique_ptr<VideoTexture>, kIcons> m_videos;
    float m_origin_x = 0, m_origin_y = 0;

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    ui::View* m_menu = nullptr;
    std::vector<Neighborhood> m_hoods;
    std::array<std::unique_ptr<ui::View>, kIcons> m_icons;
    std::array<float, kIcons> m_icon_x{};
    float m_icon_y = 0;
    size_t m_page = 0;
};

} // namespace genie
