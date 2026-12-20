#pragma once

#include "app/neighborhood_view.h"
#include "content/resource_index.h"
#include "content/wants.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace genie {

// The picked Sim's wants and fears in the Wants and Fears panel, drawn with
// the game's own parts (ui.package): a cell per slot (layout 0x49064901: the
// green or red slot, the want's icons, the burst behind a big one, the hold
// padlock), the slot-machine spin when a slot changes (its 20-frame strips
// 000B3000 and 000B3001, with ui_wf_slotmachine_lp and _stop) and the card
// that pops up over the panel for the want under the mouse (layout
// 0x49064903: its name and points, its description, the hint about holds).
class WantsPanel {
public:
    WantsPanel(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);

    bool load(std::string& error);

    // One-off sounds (by event), and a looping one that's stopped by its voice.
    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    using LoopStart = std::function<int(uint32_t event)>;
    using LoopStop = std::function<void(int voice)>;
    void set_loop_handlers(LoopStart start, LoopStop stop)
    {
        m_loop_start = std::move(start);
        m_loop_stop = std::move(stop);
    }
    // A Sim's name and head shot (RGBA), for wants about another Sim.
    using NameOf = std::function<std::string(const std::filesystem::path& character)>;
    using PictureOf = std::function<bool(const std::filesystem::path& character, int& w, int& h, std::vector<uint8_t>& rgba)>;
    void set_sim_lookup(NameOf name, PictureOf picture)
    {
        m_name_of = std::move(name);
        m_picture_of = std::move(picture);
    }

    // A catalog picture of a model (a CRES name), `size` square, for wants
    // about an object that have no icon of their own ("Learn to Make $Object").
    using ModelPicture = std::function<bool(const std::string& model, int size, std::vector<uint8_t>& rgba)>;
    void set_model_picture(ModelPicture picture) { m_model_picture = std::move(picture); }

    // The slots as the game has them now (four wants, then three fears).
    void update(const std::vector<NeighborhoodView::HudInfo::Want>& wants, uint32_t owner, bool female);
    // Draws the slots into the panel `layout` (0x49064900) drawn at (x, y).
    void draw(ui::View& layout, float x, float y);
    // The card for the slot under the mouse, over everything else; the
    // window is `width` x `height`.
    void draw_card(int width, int height);
    void mouse_move(float x, float y);
    // The slot at a point: (fear, index).
    std::optional<std::pair<bool, size_t>> slot_at(float x, float y) const;
    // Stops the spinning sound (the panel isn't shown).
    void hide();

private:
    struct Cell {
        std::unique_ptr<ui::View> view;
        gfx::FRect box;          // where it was last drawn
        NeighborhoodView::HudInfo::Want want;
        bool known = false;      // `want` holds what was last shown
        double spin = 0;         // seconds of spinning left
        double flash = 0;        // seconds of the came-true flash left
        int frame = 0;           // the strip's first frame
        double spun = 0;         // seconds spun so far
    };
    void show_slot(Cell& c);
    std::string text_for(const NeighborhoodView::HudInfo::Want& w, bool description) const;
    // A want's two icons: the game's icon, or a picture of the Sim or object
    // it's about where the want leaves that place to it.
    void show_icons(ui::View& v, ui::Element* primary, ui::Element* secondary, const NeighborhoodView::HudInfo::Want& w);
    void show_icon(ui::View& v, ui::Element* e, uint32_t icon, const std::string& picture, const NeighborhoodView::HudInfo::Want& w);
    struct Picture {
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };
    const Picture* picture(const std::string& key, const NeighborhoodView::HudInfo::Want& w);
    std::map<std::string, Picture> m_pictures;          // by "sim:<file>" / "model:<name>"; empty when it failed
    std::map<const ui::Element*, std::string> m_showing; // the picture each icon shows, if any

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    WantText m_text;
    std::array<Cell, SimWants::kWants + SimWants::kFears> m_cells;
    std::unique_ptr<ui::View> m_card;
    // The card's parts as its layout places them, before it grows to its text.
    std::vector<std::pair<ui::Element*, ui::Rect>> m_card_layout;
    uint32_t m_owner = 0;
    bool m_female = false;
    int m_hover = -1;
    float m_mouse_x = -1, m_mouse_y = -1;
    float m_panel_x = 0, m_panel_y = 0; // where the panel was last drawn
    std::chrono::steady_clock::time_point m_last{};
    int m_loop_voice = 0;
    ui::View::SoundHandler m_sound;
    LoopStart m_loop_start;
    LoopStop m_loop_stop;
    NameOf m_name_of;
    PictureOf m_picture_of;
    ModelPicture m_model_picture;
    std::mt19937 m_rng{std::random_device{}()};
};

} // namespace genie
