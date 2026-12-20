#pragma once

#include "content/family_ties.h"
#include "content/resource_index.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace genie {

// Live mode's family tree (the Relationships panel's Family Tree button):
// the game's "Family Tree of %s" dialog (ui.package 0x49065190) with the
// Sim's portrait in the middle, framed in green, their parents and
// grandparents above, brothers, sisters and spouse beside them, children
// and grandchildren below, all joined by lines. The dead are shown in grey;
// a Sim with more family than the tree shows has "..." under them, and a
// click on any Sim redraws the tree around them. OK closes it.
class FamilyTreePopup {
public:
    FamilyTreePopup(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);

    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    // A Sim's name and head shot, from their character file.
    using NameLookup = std::function<std::string(const std::filesystem::path& character)>;
    using PortraitLookup = std::function<bool(const std::filesystem::path& character, int& w, int& h, std::vector<uint8_t>& rgba)>;
    void set_lookups(NameLookup name, PortraitLookup portrait)
    {
        m_name = std::move(name);
        m_portrait = std::move(portrait);
    }
    bool load(std::string& error);

    // Opens the tree around `focus` (a Sim in `graph`).
    void open(FamilyGraph graph, uint16_t focus);
    void close();
    bool is_open() const { return m_open; }

    // In view pixels. While open the dialog takes every mouse event.
    void draw(int width, int height);
    void mouse_move(float x, float y);
    void mouse_down(float x, float y);
    void mouse_up(float x, float y);
    // The name of the Sim under the mouse, or the button's tip.
    std::string tooltip() const;

private:
    void refocus(uint16_t focus);
    // Where each node is drawn, as last laid out: its box in view pixels.
    struct Placed {
        gfx::FRect box;
        size_t node = 0;
    };
    void place(int width, int height);
    int node_at(float x, float y) const; // into m_placed, or -1
    const gfx::Texture* face(uint16_t id);
    const gfx::Texture* ui_texture(uint32_t instance);
    // Drawing clipped to the tree's area.
    void fill(gfx::FRect r, gfx::Color c);
    void blit(const gfx::Texture& t, gfx::FRect src, gfx::FRect dst);

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    ui::View::SoundHandler m_sound;
    NameLookup m_name;
    PortraitLookup m_portrait;
    std::unique_ptr<ui::View> m_view;
    std::string m_title; // "Family Tree of %s" in the player's language
    bool m_open = false;
    FamilyGraph m_graph;
    uint16_t m_focus = 0;
    FamilyTreeLayout m_layout;
    float m_x = 0, m_y = 0;      // the dialog's top left
    gfx::FRect m_clip;           // the tree's area
    std::vector<Placed> m_placed;
    int m_hover = -1, m_pressed = -1;
    std::map<uint16_t, std::unique_ptr<gfx::Texture>> m_faces;
    std::map<uint16_t, bool> m_no_face;
    std::map<uint32_t, std::unique_ptr<gfx::Texture>> m_ui_textures;
};

} // namespace genie
