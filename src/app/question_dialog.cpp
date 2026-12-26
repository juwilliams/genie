#include "app/question_dialog.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {
namespace {

constexpr int kWidth = 430, kSide = 18, kTextWidth = kWidth - 2 * kSide - 2, kGutter = 5;
constexpr int kTitleTop = 13, kTitleHeight = 32, kMessageTop = kTitleTop + kTitleHeight;
constexpr int kButtonWidth = 122, kButtonHeight = 33, kButtonGap = 10;
constexpr int kLeastMessage = 58; // two lines, as the game's own has
constexpr uint32_t kMessage = 0x000a0000, kTitle = 0x000a0010, kFirstButton = 0x000a0001;
constexpr const char* kMessageStyle = "GenSubHeader";

} // namespace

std::string question_layout(const Question& question, int message_height)
{
    const int message_bottom = kMessageTop + std::max(message_height, kLeastMessage);
    const int button_top = message_bottom + 14, height = button_top + kButtonHeight + 14;
    // The texts themselves are set on the elements: they may hold quotes.
    std::string out = std::format("<LEGACY clsid=GZWinGen iid=IGZWinGen area=(0,0,{},{}) fill=no >\n<CHILDREN>\n", kWidth, height);
    out += std::format("<LEGACY clsid=GZWinBMP iid=IGZWinBMP area=(0,0,{},{}) image={{499db772,a9500615}} edgeimage=yes >\n", kWidth, height);
    const auto text = [&](uint32_t id, int top, int bottom, const char* style) {
        out += std::format("<LEGACY clsid=GZWinText iid=IGZWinText id=0x{:08x} area=({},{},{},{}) font={} align=lefttop wrapped=yes "
                           "opaque=no forecolor=(5,6,113) gutters=({},{}) >\n",
            id, kSide, top, kSide + kTextWidth, bottom, style, kGutter, kGutter);
    };
    text(kTitle, kTitleTop, kMessageTop, "GenHeader");
    text(kMessage, kMessageTop, message_bottom, kMessageStyle);
    const int count = static_cast<int>(question.buttons.size());
    int x = (kWidth - count * kButtonWidth - (count - 1) * kButtonGap) / 2;
    for (int i = 0; i < count; ++i, x += kButtonWidth + kButtonGap) {
        out += std::format("<LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x{:08x} area=({},{},{},{}) image={{499db772,a96d0625}} "
                           "font=NeighborhoodSubHeader colorfontnormal=(5,6,113) colorfonthilited=(5,6,113) showcaption=yes style=standard align=center "
                           "btnclicksnd={{00000000,ff4a5202}} >\n",
            kFirstButton + static_cast<uint32_t>(i), x, button_top, x + kButtonWidth, button_top + kButtonHeight);
    }
    return out + "</CHILDREN>\n";
}

QuestionDialog::QuestionDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language)
    : m_renderer(renderer), m_resources(resources), m_font(font), m_styles(styles), m_language(language)
{
}

int QuestionDialog::message_height(const std::string& message) const
{
    ui::Font* font = m_styles && m_styles->font(kMessageStyle) ? m_styles->font(kMessageStyle) : m_font;
    if (!font) return 0;
    const float size = m_styles ? m_styles->size(kMessageStyle, 12.0f) : 12.0f;
    // Counted as the view breaks them, a word at a time.
    int lines = 0;
    for (size_t at = 0; at <= message.size();) {
        const size_t end = std::min(message.find('\n', at), message.size());
        float used = 0;
        const float space = font->measure(" ", size);
        ++lines;
        for (size_t word = at; word < end;) {
            const size_t stop = std::min(message.find(' ', word), end);
            const float w = font->measure(std::string_view(message).substr(word, stop - word), size);
            if (used > 0 && used + space + w > kTextWidth - 2 * kGutter) {
                ++lines;
                used = 0;
            }
            used += (used > 0 ? space : 0) + w;
            word = stop + 1;
        }
        at = end + 1;
    }
    return static_cast<int>(std::ceil(static_cast<float>(lines) * font->line_height(size))) + 2 * kGutter;
}

void QuestionDialog::open(const Question& question)
{
    m_answer.reset();
    m_buttons = static_cast<int>(question.buttons.size());
    if (!m_buttons) return;
    auto view = std::make_unique<ui::View>(m_renderer, m_resources);
    view->set_font(m_font, m_styles);
    view->set_language(m_language);
    view->set_sound_handler(m_sound);
    std::string error;
    if (!view->load_text(question_layout(question, message_height(question.message)), error)) {
        // Nothing to press: the first answer, as before there was a dialog.
        log::warn("Question dialog unavailable: {}", error);
        m_answer = 0;
        return;
    }
    view->set_caption(kTitle, question.title);
    view->set_caption(kMessage, question.message);
    for (int i = 0; i < m_buttons; ++i) view->set_caption(kFirstButton + static_cast<uint32_t>(i), question.buttons[static_cast<size_t>(i)]);
    m_view = std::move(view);
}

void QuestionDialog::close()
{
    m_view.reset();
}

void QuestionDialog::draw(int width, int height)
{
    if (!m_view || !m_view->root()) return;
    const auto& area = m_view->root()->area;
    const float x = std::floor((static_cast<float>(width) - area.w) / 2), y = std::floor((static_cast<float>(height) - area.h) / 2);
    m_view->set_offset(x, y);
    m_view->draw_at(x, y);
}

void QuestionDialog::mouse_move(float x, float y)
{
    if (m_view) m_view->on_mouse_move(x, y);
}

void QuestionDialog::mouse_down(float x, float y)
{
    if (!m_view) return;
    m_view->on_mouse_move(x, y);
    m_view->on_mouse_down(x, y);
}

void QuestionDialog::mouse_up(float x, float y)
{
    if (!m_view || !m_view->on_mouse_up(x, y)) return;
    const ui::Element* b = m_view->clicked();
    if (b && b->id >= kFirstButton && b->id < kFirstButton + static_cast<uint32_t>(m_buttons)) answer(static_cast<int>(b->id - kFirstButton));
}

void QuestionDialog::answer(int button)
{
    if (!m_view) return;
    m_answer = button;
    close();
}

} // namespace genie
