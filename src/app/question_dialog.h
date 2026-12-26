#pragma once

#include "content/resource_index.h"
#include "gfx/renderer2d.h"
#include "ui/font.h"
#include "ui/ui_view.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace genie {

// What a script asks the player: a message with one to three buttons ("Take
// Job", "Look Again", "End Search").
struct Question {
    std::string title, message;
    std::vector<std::string> buttons;
};

// The layout for a question in the look of the game's own Yes and No dialog
// (ui.package 0x6CA51466), as a UI script: the panel as tall as `lines` of
// message need, the buttons in a row under it.
std::string question_layout(const Question& question, int message_height);

// The dialog that asks it, in the middle of the screen. It takes every mouse
// event while it's open.
class QuestionDialog {
public:
    QuestionDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language);

    void set_sound_handler(ui::View::SoundHandler handler) { m_sound = std::move(handler); }

    void open(const Question& question);
    void close();
    bool is_open() const { return m_view != nullptr; }

    // In view pixels.
    void draw(int width, int height);
    void mouse_move(float x, float y);
    void mouse_down(float x, float y);
    void mouse_up(float x, float y);
    // The first and the last button, as Enter and Esc press them.
    void accept() { answer(0); }
    void cancel() { answer(m_buttons - 1); }

    // The answer, once: the button pressed, by its place.
    std::optional<int> take_answer() { return std::exchange(m_answer, std::nullopt); }

private:
    void answer(int button);
    int message_height(const std::string& message) const;

    gfx::Renderer2D* m_renderer;
    const ResourceIndex& m_resources;
    ui::Font* m_font;
    const ui::FontStyles* m_styles;
    uint8_t m_language;
    ui::View::SoundHandler m_sound;
    std::unique_ptr<ui::View> m_view;
    int m_buttons = 0;
    std::optional<int> m_answer;
};

} // namespace genie
