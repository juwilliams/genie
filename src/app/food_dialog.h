#pragma once

#include "content/resource_index.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace genie {

// What a shop's food dialog starts from, and the arithmetic behind it: the
// units the family has, the room in its fridges, what a unit costs and what
// having it delivered does.
struct FoodOrder {
    static constexpr int kStep = 10;  // units an arrow adds or takes off
    static constexpr int kFirst = 20; // units it opens with, when they fit

    int have = 0;
    int room = 0; // the fridges' capacity, what's in them included
    int unit_cost = 1;
    int delivery = 0;
    int units = 0; // to buy

    static FoodOrder opening(int have, int unit_cost, int delivery, int room);
    int most() const { return room > have ? room - have : 0; }
    void change(int steps);
    int food_cost() const { return units * unit_cost; }
    int total_cost() const { return food_cost() + delivery; }
    // How full the fridges will be, 0 to 1.
    float fill() const;
};

// The game's "Buy Food" dialog (ui.package 0x2CB242F8): a gauge of how full
// the fridges will be, two arrows to buy more or less, and what it costs.
class FoodDialog {
public:
    FoodDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);

    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }
    bool load(std::string& error);

    void open(const FoodOrder& order);
    void close();
    bool is_open() const { return m_open; }

    // In view pixels. While open the dialog takes every mouse event.
    void draw(int width, int height);
    void mouse_move(float x, float y);
    void mouse_down(float x, float y);
    void mouse_up(float x, float y);
    // OK and Cancel, as their buttons and keys do.
    void accept();
    void cancel();
    std::string tooltip() const;

    // The answer, once: the units bought, or -1 for cancelled.
    std::optional<int> take_answer();

private:
    void show_amounts();

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    ui::View::SoundHandler m_sound;
    std::unique_ptr<ui::View> m_view;
    std::unique_ptr<gfx::Texture> m_gauge; // the gauge's shape, in the fill's color
    bool m_open = false;
    FoodOrder m_order;
    int m_held = 0;      // the arrow held down: 1 more, -1 less
    std::chrono::steady_clock::time_point m_repeat; // when it counts again
    std::optional<int> m_answer;
};

} // namespace genie
