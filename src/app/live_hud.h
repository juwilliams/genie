#pragma once

#include "app/family_tree_popup.h"
#include "app/food_dialog.h"
#include "app/neighborhood_view.h"
#include "app/notification_tray.h"
#include "app/question_dialog.h"
#include "app/wants_panel.h"
#include "content/buy_catalog.h"
#include "content/image.h"
#include "content/resource_index.h"
#include "core/config.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <filesystem>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace genie {

struct Portrait {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

// Live mode's control panel, built from the game's own layouts in
// ui.package: the puck (modes, camera, walls, floors, funds) in the bottom
// left corner and, beside it, the picked Sim's panel (portrait, age, clock,
// speeds, aspiration, mood and the panel tabs), with the Needs panel opening
// out of it. The layouts hold every state side by side; this picks and places
// the parts for the current state as the game does.
class LiveHud {
public:
    LiveHud(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);

    // Set before load(): plays the buttons' click sounds.
    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    // Set before load(): starts a looping sound by event (its voice) and
    // stops it, for the Wants and Fears panel's slot machine.
    void set_loop_sound_handlers(WantsPanel::LoopStart start, WantsPanel::LoopStop stop)
    {
        m_loop_start = std::move(start);
        m_loop_stop = std::move(stop);
    }
    // The want or fear under the mouse, as (fear, slot), for its right-click hold.
    std::optional<std::pair<bool, size_t>> want_slot_at(float x, float y) const;
    // The settings the Options pages show and change; `changed` is called
    // after each change (to apply and save them).
    void set_settings(Config* settings, std::function<void()> changed)
    {
        m_settings = settings;
        m_settings_changed = std::move(changed);
    }
    bool load(std::string& error);
    bool loaded() const { return m_loaded; }
    // The neighbourhood's family trees, for the Relationships panel's Family
    // Tree button (null when there's no lot).
    void set_family_source(std::function<const FamilyGraph*()> source) { m_family_source = std::move(source); }
    // The family tree popup is open: it takes the mouse until it's closed.
    bool family_tree_open() const { return m_family_tree && m_family_tree->is_open(); }
    // Opens it for the picked Sim, as the Family Tree button does; false with no Sim picked.
    bool open_family_tree();
    // The shops' "Buy Food" dialog; like the family tree it takes the mouse
    // while it's open. Null when the game has none.
    FoodDialog* food_dialog() { return m_food_dialog.get(); }
    QuestionDialog& question_dialog() { return *m_question; }
    bool question_open() const { return m_question && m_question->is_open(); }
    bool food_dialog_open() const { return m_food_dialog && m_food_dialog->is_open(); }
    // Draws the catalog's pictures: an object's model, or a covering's
    // material, as `size` x `size` RGBA, top row first.
    using Thumbnailer = std::function<bool(const BuyItem& item, int size, std::vector<uint8_t>& rgba)>;
    void set_thumbnailer(Thumbnailer thumbnailer) { m_thumbnailer = std::move(thumbnailer); }

    // Called when a catalog object is clicked in Buy mode, to start placing
    // it; returns false when it can't be (the pick is then dropped).
    using PickHandler = std::function<bool(const BuyItem& item)>;
    void set_pick_handler(PickHandler handler) { m_pick_handler = std::move(handler); }
    // Called when a Build mode catalog item is clicked (a tool, or a floor or
    // wall covering to paint with); returns false when it can't be used.
    void set_build_pick_handler(PickHandler handler) { m_build_pick_handler = std::move(handler); }
    // Build mode's panel is the one showing.
    bool build_mode() const { return m_loaded && m_mode == Mode::Build && !m_options_open; }
    // Buy mode's panel is the one showing.
    bool buy_mode() const { return m_loaded && m_mode == Mode::Buy && !m_options_open; }
    // The catalog's picked object is no longer held (placed, put back, sold).
    void clear_catalog_pick() { m_catalog_picked.reset(); }
    bool has_catalog_pick() const { return m_catalog_picked.has_value(); }

    // The notification tray down the top right (notification_tray.cpp):
    // a script's notice put up, changed or taken down. A Sim's head shot is
    // found from the notice's character file.
    void notice(const NeighborhoodView::NoticeEvent& event);
    NotificationTray* notifications() { return m_notifications.get(); }

    // Fills the panels from the game's state.
    void update(const NeighborhoodView::HudInfo& info);
    // Draws anchored to the bottom left of a `width` x `height` pixel view.
    void draw(int width, int height);

    // Mouse in view pixels. Each returns true when the HUD took the event, so
    // it shouldn't reach the world behind.
    bool mouse_move(float x, float y);
    bool mouse_down(float x, float y);
    // A command for the view when a button was clicked.
    // `sim` gets the walker to pick for SelectSim.
    bool mouse_up(float x, float y, std::optional<NeighborhoodView::HudCommand>& command, int& sim);

    // The tooltip of the button under the mouse, if any.
    std::string tooltip() const;

    // Keys the control panel answers, as the game's shortcuts.
    enum class Key { F1, F2, F3, F4, F5, C, V };
    void press(Key key);
    // What the panel asks of the game, once per ask.
    enum class Action { None, LeaveLot, MainMenu, Snapshot, Undo, Redo };
    Action take_action() { const Action a = m_action; m_action = Action::None; return a; }

private:
    void lay_out();
    // The game's modes, each with its own panel beside the puck; Options
    // takes the place of the mode's panel while it's open.
    enum class Mode { Live, Buy, Build };
    void set_mode(Mode mode);
    void toggle_options();
    // The panel beside the puck when it isn't the Sim panel (null in live mode).
    ui::View* side_panel() const;
    // The views taking the mouse now, bottom to top.
    std::vector<ui::View*> active_views() const;
    // A Buy or Build panel's category button: opens its sort (0x?a?00 -> 0x?b?00).
    void open_sort(ui::View& view, uint32_t button);
    void open_option_page(uint32_t button);
    // Buy mode's catalog by function or by room.
    void set_buy_sort(bool by_room);
    bool handle_side_click(ui::View& view, const ui::Element& b);
    void set_portrait(const std::filesystem::path& character);
    // A Sim's head shot from its character file, on a see-through background.
    const Portrait* portrait(const std::filesystem::path& character);
    void draw_meter(const ui::Element& e, float x, float y, float w, float h);
    // The picked Sim's action queue in the top left corner (action_queue_hud.cpp):
    // a picture of what each action is with, what it's doing now first; a
    // click on one cancels it.
    void update_queue();
    void draw_queue();
    int queue_at(float x, float y) const; // the action under the mouse, or -1
    const gfx::Texture* queue_picture(const NeighborhoodView::HudInfo::Action& action);
    std::unordered_map<std::string, std::unique_ptr<gfx::Texture>> m_queue_models;     // by model
    std::unordered_set<std::string> m_queue_models_failed;
    std::map<std::filesystem::path, std::unique_ptr<gfx::Texture>> m_queue_portraits; // by character file
    std::unique_ptr<gfx::Texture> m_queue_frame, m_queue_cancel, m_queue_walk;
    std::vector<gfx::FRect> m_queue_boxes; // as last drawn
    // Each action's place in the row, animated: a new one pops in a few
    // places past the end and slides left to its place; the rest slide up
    // when one ahead of them is done.
    struct QueueSlot {
        std::string key;            // what the action is, to follow it from frame to frame
        float x = 0, from_x = 0;    // where it is, and where its slide began
        double slide_start = 0;     // seconds (steady clock)
        double born = 0;
    };
    std::vector<QueueSlot> m_queue_slots;
    int m_queue_hover = -1, m_queue_pressed = -1;
    // The Sim panel's tabs, each opening its panel in the band after the mood meter.
    enum class Tab { None, Needs, Relationships, Career, Simology, Rewards };
    ui::View* tab_view(Tab tab) const;
    // Fill the open panel from m_info.
    void fill_simology();
    void fill_career();
    void fill_rewards();
    void fill_relations();
    const std::string& sim_name(const std::filesystem::path& character);
    // Buy mode's catalog: the objects the picked sort shows, a page at a
    // time in the panel's grid (3 by 2, or 3 by 4 expanded), each object's
    // description popping up over the panel while the mouse is on it.
    void filter_catalog();
    size_t catalog_page_size() const { return static_cast<size_t>(m_catalog_columns) * (m_catalog_expanded ? 4 : 2); }
    // The catalog stretches to the right as the window allows, as the game's
    // does: up to kCatalogColumns columns of pictures (the layout has room for 3).
    static constexpr int kCatalogColumns = 13;
    void fit_catalog();
    void fit_buy_end();
    void fit_build_end();
    // The open tab panel's vertical stretch onto the band (y * sy + ty), and the mouse's way back.
    float m_tab_sy = 1, m_tab_ty = 0;
    float view_y(const ui::View* v, float y) const;
    std::optional<float> m_build_catalog_x; // where fit_build_end puts the catalog
    int m_catalog_columns = 3;
    // The catalog's parts as the layout places them, before stretching.
    std::unordered_map<ui::Element*, ui::Rect> m_catalog_layout;
    void draw_catalog(const ui::Element& holder, float x, float y);
    const gfx::Texture* thumbnail(const BuyItem& item);
    // Build mode's tools that the game lists in the catalog (Wall Tool, Room Tool).
    void add_build_tools();
    void show_product(std::optional<size_t> item);
    void draw_product();
    void draw_wrapped(std::string_view text, float x, float y, float w, float h, float size, ui::Color color, bool centered = true,
        ui::Font* font = nullptr);
    // The Rewards tab (the inventory in later games): the Sim's inventory, or a rewards catalog.
    enum class RewardsView { Inventory, Aspiration, Career } m_rewards_view = RewardsView::Inventory;

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    std::unique_ptr<ui::View> m_puck, m_panel, m_needs, m_wants;
    // The wants and fears in the Wants and Fears panel (wants_panel.cpp).
    std::unique_ptr<WantsPanel> m_wants_panel;
    WantsPanel::LoopStart m_loop_start;
    WantsPanel::LoopStop m_loop_stop;
    std::unique_ptr<ui::View> m_relations, m_career, m_simology, m_rewards;
    // The Relationships panel's Family Tree button's popup.
    std::unique_ptr<FamilyTreePopup> m_family_tree;
    std::unique_ptr<FoodDialog> m_food_dialog;
    std::unique_ptr<QuestionDialog> m_question; // what a Sim's script asks
    std::unique_ptr<NotificationTray> m_notifications;
    // The tray shows (and takes the mouse) in live mode, as the game's.
    bool tray_shown() const { return m_notifications && m_loaded && !side_panel() && !family_tree_open() && !food_dialog_open() && !question_open(); }
    std::function<const FamilyGraph*()> m_family_source;
    std::unique_ptr<ui::View> m_options, m_buy, m_build, m_option_page;
    uint32_t m_option_page_id = 0;
    Config* m_settings = nullptr;
    std::function<void()> m_settings_changed;
    Mode m_mode = Mode::Live;
    bool m_options_open = false;
    // The Wall Display button: the mode's picture on the puck, and its
    // flyout of the four modes, open after a click on it.
    bool m_walls_open = false;
    void show_wall_display();
    Action m_action = Action::None;
    float m_side_x = 0, m_side_y = 0, m_page_x = 0, m_page_y = 0;
    // The Relationships panel's cells, one per Sim shown, and which of
    // m_info.relations each shows.
    std::vector<std::unique_ptr<ui::View>> m_relation_cells;
    std::vector<size_t> m_cell_relation;
    int m_relation_page = 0;
    // Which Sims the Relationships panel lists: everyone, family, friends or the household.
    enum class Filter { All, Family, Friends, Household } m_relation_filter = Filter::All;
    std::map<std::filesystem::path, std::string> m_names;
    // The Needs panel's motive cells, by the slot each fills.
    std::map<const ui::Element*, std::unique_ptr<ui::View>> m_motive_cells;
    // The row of the game's colour strip each cell's bar shows, so it's only remade on change.
    std::map<const ui::Element*, int> m_motive_rows;
    int m_mood_column = -1; // the mood meter's column of its fill picture
    // The game's pictures the bars are made from, decoded, by instance.
    std::map<uint32_t, std::optional<genie::Image>> m_ui_images;
    const genie::Image* ui_image(uint32_t instance);
    // Parts of the Sim panel that move right to make room for the Wants and
    // Fears panel, with their x as the layout has it.
    std::vector<std::pair<ui::Element*, float>> m_after_wants;
    // One portrait button per household member, stacked above the puck.
    struct Member {
        std::unique_ptr<ui::View> view;
        std::filesystem::path character;
        int walker = -1;
        float x = 0, y = 0;
    };
    std::vector<Member> m_family;
    std::map<std::filesystem::path, std::shared_ptr<Portrait>> m_portraits;
    bool m_loaded = false;
    Tab m_tab = Tab::None;
    NeighborhoodView::HudInfo m_info;
    std::filesystem::path m_portrait_for;
    bool m_portrait_set = false;
    int m_width = 0, m_height = 0;
    float m_mouse_x = -1, m_mouse_y = -1;
    // Where each layout is drawn, in view pixels.
    float m_puck_x = 0, m_puck_y = 0, m_panel_x = 0, m_panel_y = 0, m_needs_x = 0, m_needs_y = 0, m_wants_x = 0, m_wants_y = 0;
    float m_tab_x = 0, m_tab_y = 0; // the open panel (not Needs)
    ui::View::SoundHandler m_sound;

    Thumbnailer m_thumbnailer;
    PickHandler m_pick_handler, m_build_pick_handler;
    std::vector<BuyItem> m_catalog;
    bool m_catalog_loaded = false;
    // What the catalog shows: a function (BuyFunction bit) and its
    // sub-categories, or a room (BuyRoom bit) and maybe a function in it.
    bool m_buy_by_room = false;
    uint16_t m_buy_function = 0, m_buy_subsort = 0xFFFF, m_buy_room = 0;
    // Build mode's: the open category's button (0xa?00, 0 for none) and the
    // picked sub-category's (0xb?x0, 0 for all of it).
    uint32_t m_build_category = 0, m_build_subsort = 0;
    // The Terrain panel's brush size button that's down (small, medium,
    // large: 0xb751-0xb753), and a command a panel button gives the view.
    uint32_t m_brush = 0xb752;
    void latch_brush(ui::View& view);
    std::optional<NeighborhoodView::HudCommand> m_side_command;
    std::vector<size_t> m_catalog_shown; // into m_catalog
    int m_catalog_page = 0;
    bool m_catalog_expanded = false;
    struct CatalogCell {
        gfx::FRect box; // view pixels
        size_t item = 0;
    };
    std::vector<CatalogCell> m_catalog_cells; // the page as last drawn
    std::optional<size_t> m_catalog_hover, m_catalog_picked;
    std::unordered_map<uint32_t, std::unique_ptr<gfx::Texture>> m_thumbs; // by GUID
    std::unordered_set<uint32_t> m_thumbs_failed;
    int m_thumbs_this_frame = 0;
    // The description popup (0x49063003) and the object it shows.
    std::unique_ptr<ui::View> m_product;
    std::optional<size_t> m_product_item;
    std::vector<std::string> m_rating_names;
    std::string m_product_ratings; // "Hunger: %d", ..., "+ Cooking", ...
};

} // namespace genie
