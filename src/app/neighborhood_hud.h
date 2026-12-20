#pragma once

#include "content/neighborhood.h"
#include "content/neighborhood_households.h"
#include "content/neighborhood_catalog.h"
#include "content/resource_index.h"
#include "content/string_table.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "core/config.h"
#include "ui/ui_view.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <set>
#include <utility>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

struct CreatedFamily;

// One page of a neighborhood's story: a snapshot and its text.
struct StoryPage {
    std::filesystem::path snapshot;
    std::string text;
};

// The neighborhood view's interface, built from the game's own layouts in
// ui.package as the game shows them over a neighborhood:
// - the neighborhood puck in the bottom left corner (Families, Lots & Houses,
//   Decorations, Neighborhood Story and Options, the camera buttons),
// - the panels the puck opens beside it (the Families bin, the Lots & Houses
//   bin with its empty lots, the Decorations catalog, the options),
// - the card that pops up over the lot under the mouse (its family, address,
//   size and bio, or "For Sale"),
// - the lot's dialog when it's clicked (the family, its bio and members,
//   Enter Lot), and the neighborhood's welcome story.
class NeighborhoodHud {
public:
    enum class Command {
        None,
        ZoomIn,
        ZoomOut,
        RotateLeft,
        RotateRight,
        EnterLot,     // the lot is in `lot`
        CreateFamily, // Create New Family, in the Families bin
        MoveIn,       // a family from the bin moved onto `lot`: open it
        CreateLot,    // a new empty lot was named: see new_lot_name(), new_lot_community()
        MainMenu,
        Quit,
    };

    NeighborhoodHud(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles,
        uint8_t language);

    // Set before load(): plays the buttons' click sounds.
    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    // The settings the Options pages show and change; `changed` is called
    // after each change (to apply and save them).
    void set_settings(Config* settings, std::function<void()> changed)
    {
        m_settings = settings;
        m_settings_changed = std::move(changed);
    }
    bool load(std::string& error);
    bool loaded() const { return m_loaded; }

    // Reads the neighborhood's households, lots and story. `storytelling` is
    // the UserData/Storytelling folder that holds neighborhood albums.
    // With `welcome`, the story opens, as the game does on arriving.
    void set_neighborhood(const Neighborhood& hood, const std::filesystem::path& storytelling, bool welcome);

    // The lot under the mouse in the world (-1 for none), each frame.
    void set_hovered_lot(int32_t lot);
    // A family made in Create a Sim: joins the Families bin, as in the game,
    // with its members' head shots and first names. Kept in memory only (not
    // written to the neighborhood), and kept while this neighborhood is open
    // again later in the session. The bin opens with it picked.
    void add_created_family(const CreatedFamily& family);
    // A picture of a lot (its neighborhood model) for the cards and dialogs.
    void set_lot_picture(int32_t lot, int width, int height, std::vector<uint8_t> rgba);
    bool has_lot_picture(int32_t lot) const { return m_lot_pictures.contains(lot); }
    // A click (not a drag) on a lot in the world: opens its dialog, or with a
    // family picked in the Families bin, asks to move them in.
    void lot_clicked(int32_t lot);

    // A family is picked in the Families bin and the mouse is out over the
    // world: the move-in cursor shows, with the family's picture beside it,
    // and a click on a lot asks to move them in (as in the game).
    bool moving_in() const;
    // The lots families live on (those moved in this session too), for the
    // plumbobs over them.
    std::vector<int32_t> family_lots() const;
    // The Sims of the family moved onto `lot` from the bin this session
    // (none for a lot whose family the game placed there): each by its
    // character file, or for Create a Sim's new Sims, the body made there.
    std::vector<MovingSim> moved_in_sims(int32_t lot) const;
    // A new empty lot (neighborhood_hud_lots.cpp): the size picked in the
    // bin's Empty Lots (as the game names it, "Small Lot (3x2)": 3, 2), 0 x 0
    // when none is carried; lot_placed() when it's been clicked down (asks
    // its name and type); then, after Command::CreateLot, its name and type,
    // and add_lot() once it's made. Kept in memory like a family moved in.
    std::pair<int, int> placing_lot() const;
    void lot_placed();
    bool naming_lot() const { return m_lot_type_open; }
    const std::string& new_lot_name() const { return m_new_lot_name; }
    bool new_lot_community() const { return m_new_lot_community; }
    void add_lot(const LotSummary& lot);
    // Typing a name: text from SDL's text input, and the keys while typing.
    bool typing() const { return m_lot_type_open; }
    void text_input(const char* utf8);
    void typing_key(int keycode, Command& command) { lot_type_key(keycode, command); }

    // Draws over a `width` x `height` pixel view.
    void draw(int width, int height);

    // Mouse in view pixels; each returns true when the interface took the
    // event, so it shouldn't reach the world behind.
    bool mouse_move(float x, float y);
    bool mouse_down(float x, float y);
    bool mouse_up(float x, float y, Command& command, int32_t& lot);
    // F1-F5 open the puck's panels; Esc closes the dialog or the open panel.
    // True when the key was used.
    bool key_down(int keycode);
    // A dialog or the story is open: the world behind doesn't take clicks.
    bool modal() const { return m_dialog_lot != 0 || m_story_open || m_confirm_open || m_lot_type_open; }

    // The Decorations panel (neighborhood_hud_decorations.cpp): the catalog's
    // groups and pictures, and its tools. What it asks of the neighborhood
    // is taken each frame (take_decoration_requests) and what the
    // neighborhood is doing given back (set_decoration_state).
    struct DecorationRequest {
        enum Kind { Tool, Undo, Redo } kind = Tool;
        DecorationTool tool = DecorationTool::None;
        uint32_t guid = 0; // the decoration picked (with DecorationTool::Place)
    };
    // Draws a decoration's picture from its model.
    using DecorationThumbnailer = std::function<bool(const DecorationItem& item, int size, std::vector<uint8_t>& rgba)>;
    void set_decoration_thumbnailer(DecorationThumbnailer thumbnailer) { m_deco_thumbnailer = std::move(thumbnailer); }
    std::vector<DecorationRequest> take_decoration_requests() { return std::exchange(m_deco_requests, {}); }
    bool decorating() const { return m_loaded && m_panel == Panel::Decorations; }
    void set_decoration_state(DecorationTool tool, uint32_t held, bool can_undo, bool can_redo);

private:
    enum class Panel { None, Families, Lots, Decorations, Options };
    struct Layout {
        std::unique_ptr<ui::View> view;
        float x = 0, y = 0;
    };
    // A tile in a panel's browser.
    struct Tile {
        float x = 0, y = 0, w = 0, h = 0;
        int index = -1;
    };

    bool make(uint32_t instance, Layout& layout, std::string& error);
    void lay_out();
    void open_panel(Panel panel);
    void open_dialog(int32_t lot);
    void fill_card();
    void fill_dialog();
    void fill_story();
    void fill_family_card(const Household& household);
    std::string lot_size_text(const LotSummary& lot);
    std::string text(uint32_t group, uint32_t instance, uint32_t index);
    // The household's members side by side, as the game's family snapshots show them.
    const gfx::Texture* family_picture(const Household& household);
    const SimCard* sim_card(uint32_t guid);
    const gfx::Texture* texture_of(const std::vector<uint8_t>& rgba, int w, int h, std::string key);
    std::string tooltip() const;
    // The families shown in the bin's browser, and the tiles it draws them in.
    std::vector<Tile> family_tiles() const;
    void draw_family_browser();
    void draw_tooltip(const std::string& tip);
    // The family picked in the Families bin, or null.
    const Household* picked_family() const;
    // Moving the picked family in: the game's question for `lot` (Yes / No),
    // or why they can't (OK).
    void open_move_in(int32_t lot);
    void close_move_in();
    // The picked family's picture beside the mouse, as the game carries it.
    void draw_carried_family();
    // The Decorations panel.
    std::vector<DecorationItem> m_deco_items;
    bool m_deco_loaded = false;
    std::string m_deco_sort = "flora";
    std::vector<size_t> m_deco_shown; // the group's, as indices into m_deco_items
    int m_deco_page = 0;
    bool m_deco_expanded = false;
    struct DecoCell {
        gfx::FRect box;
        size_t item = 0;
    };
    std::vector<DecoCell> m_deco_cells;
    std::optional<size_t> m_deco_hover;
    std::map<uint32_t, std::unique_ptr<gfx::Texture>> m_deco_thumbs;
    std::set<uint32_t> m_deco_thumbs_failed;
    DecorationThumbnailer m_deco_thumbnailer;
    std::vector<DecorationRequest> m_deco_requests;
    DecorationTool m_deco_tool = DecorationTool::None;
    uint32_t m_deco_held = 0;
    bool m_deco_can_undo = false, m_deco_can_redo = false;
    void show_decoration_sort(const std::string& sort);
    int decoration_pages() const;
    void prepare_decorations();
    void draw_decorations();
    const gfx::Texture* decoration_thumbnail(const DecorationItem& item, int& budget);
    void decorations_hover(float x, float y);
    std::string decoration_tip() const;
    void pick_decoration_tool(DecorationTool tool, uint32_t guid = 0);
    bool decorations_mouse_up(float x, float y);
    bool decoration_key(int keycode);

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    ui::View::SoundHandler m_sound;
    bool m_loaded = false;

    Layout m_puck, m_families, m_lots, m_decorations, m_options, m_story, m_card, m_family_card, m_dialog;
    // The game's small Yes / No message box, for moving a family in.
    Layout m_confirm;
    bool m_confirm_open = false;
    bool m_confirm_ask = false;      // Yes / No (else just OK)
    int32_t m_confirm_lot = 0;       // the lot asked about
    uint32_t m_confirm_family = 0;   // the household asked about
    ui::Rect m_confirm_yes_area{};   // the Yes button where the layout puts it
    // The game's "Choose Lot Type" box, naming a new lot (neighborhood_hud_lots.cpp).
    Layout m_lot_type;
    bool m_lot_type_open = false;
    std::string m_new_lot_name;
    bool m_new_lot_community = false;
    int m_empty_pick = -1;              // the Empty Lots button picked (-1: none)
    std::pair<int, int> m_empty_size{}; // its lot's size
    std::map<std::filesystem::path, std::vector<LotSummary>> m_created_lots; // this session's, by neighborhood file
    void pick_empty_lot(const ui::Element& button);
    void fill_lot_type();
    void draw_lot_type();
    void close_lot_type();
    bool lot_name_ok() const;
    bool lot_type_key(int keycode, Command& command);
    void lot_type_click(const ui::Element& b, Command& command);
    // An Options page (Graphics, Audio, Game, Camera, Credits), over the options panel.
    std::unique_ptr<ui::View> m_option_page;
    uint32_t m_option_page_id = 0;
    float m_page_x = 0, m_page_y = 0;
    Config* m_settings = nullptr;
    std::function<void()> m_settings_changed;
    void open_option_page(uint32_t button);
    void close_option_page();
    bool option_page_open() const { return m_panel == Panel::Options && m_option_page; }
    Panel m_panel = Panel::None;
    bool m_families_expanded = false;
    bool m_empty_lots = false; // the Lots & Houses bin shows its empty lots
    int m_family_page = 0;
    int m_family_hovered = -1, m_family_selected = -1;

    NeighborhoodDirectory m_hood;
    std::filesystem::path m_hood_path;
    // Families made in Create a Sim this session, by neighborhood file.
    std::map<std::filesystem::path, std::vector<std::pair<Household, std::vector<SimCard>>>> m_created;
    void add_household(Household household, std::vector<SimCard> cards);
    // Families moved in from the bin this session, by neighborhood file:
    // household instance to lot (kept in memory, not yet written to the file).
    std::map<std::filesystem::path, std::map<uint32_t, int32_t>> m_moved_in;
    // Create a Sim's new Sims' bodies, by the GUIDs given them here.
    std::map<uint32_t, MovingSim> m_new_sims;
    std::string m_hood_name;
    std::vector<StoryPage> m_pages;
    size_t m_page = 0;
    bool m_story_open = false;

    int32_t m_hovered_lot = -1;
    int32_t m_card_lot = -1;   // the lot the card was filled for
    int32_t m_dialog_lot = 0;  // the lot whose dialog is open (0: none)
    bool m_dialog_info = false; // the dialog shows the members (Info)

    std::map<int32_t, std::unique_ptr<gfx::Texture>> m_lot_pictures;
    std::map<std::string, std::unique_ptr<gfx::Texture>> m_textures;
    std::map<uint32_t, std::optional<SimCard>> m_sims;
    std::map<uint64_t, std::optional<StringTable>> m_tables;

    int m_width = 0, m_height = 0;
    float m_mouse_x = -1, m_mouse_y = -1;
    bool m_pressed = false; // a press began on the interface
    bool m_over_ui = false; // the mouse is over a panel or the puck
};

// Reads a neighborhood's story album (webentry_*.xml in the Storytelling
// folder, the one naming the neighborhood): its pages' snapshots, and their
// text, from the album or the game's text lists.
std::vector<StoryPage> load_neighborhood_story(const std::filesystem::path& storytelling, const std::string& hood_name,
    const ResourceIndex& resources, uint8_t language);

} // namespace genie
