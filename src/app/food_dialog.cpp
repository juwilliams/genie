#include "app/food_dialog.h"

#include "content/image.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace genie {
namespace {

constexpr uint32_t kUiGroup = 0xA99D8A11, kLayout = 0x2CB242F8; // "Buy Food"
constexpr uint32_t kMore = 2, kLess = 1, kGauge = 3;
constexpr uint32_t kGaugeBox = 0xccb5fd79; // what the arrows and the gauge are in
constexpr uint32_t kFoodUnits = 0x0cb613b4, kFoodCost = 0x4dadf755, kDelivery = 0x4cb613e7, kTotal = 0x4cb613f8;
constexpr uint32_t kOk = 0xacb50208, kCancel = 0xacb50200;
constexpr uint32_t kImageGroup = 0x499db772, kGaugeShape = 0x8e900040;
constexpr std::chrono::milliseconds kFirstRepeat{400}, kRepeat{80}; // an arrow held down

} // namespace

FoodOrder FoodOrder::opening(int have, int unit_cost, int delivery, int room)
{
    FoodOrder o;
    o.have = std::max(have, 0);
    o.unit_cost = std::max(unit_cost, 0);
    o.delivery = std::max(delivery, 0);
    o.room = std::max(room, 0);
    o.units = std::min(kFirst, o.most());
    return o;
}

void FoodOrder::change(int steps)
{
    units = std::clamp(units + steps * kStep, std::min(kStep, most()), most());
}

float FoodOrder::fill() const
{
    return room > 0 ? std::clamp(static_cast<float>(have + units) / static_cast<float>(room), 0.0f, 1.0f) : 0.0f;
}

FoodDialog::FoodDialog(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font, const ui::FontStyles* styles, uint8_t language)
    : m_renderer(renderer), m_resources(resources), m_font(font), m_styles(styles), m_language(language)
{
}

bool FoodDialog::load(std::string& error)
{
    m_view = std::make_unique<ui::View>(m_renderer, m_resources);
    m_view->set_font(m_font, m_styles);
    m_view->set_language(m_language);
    m_view->set_sound_handler(m_sound);
    if (!m_view->load(ResourceKey{type_ids::UIScript, kUiGroup, kLayout, 0}, error)) {
        m_view.reset();
        return false;
    }
    // The layout has the empty gauge and its outline; what fills it is its
    // shape in the outline's color, cut off at the level.
    if (auto data = m_resources.read(ResourceKey{type_ids::Image, kImageGroup, kGaugeShape, 0}, error)) {
        if (auto shape = decode_image(*data, error)) {
            for (size_t i = 0; i + 3 < shape->rgba.size(); i += 4) shape->rgba[i] = 5, shape->rgba[i + 1] = 6, shape->rgba[i + 2] = 113;
            m_gauge = m_renderer->create_texture(shape->width, shape->height, shape->rgba.data());
        }
    }
    if (!m_gauge) log::warn("Buy Food's gauge unavailable: {}", error);
    return true;
}

void FoodDialog::open(const FoodOrder& order)
{
    if (!m_view) return;
    m_order = order;
    m_open = true;
    m_held = 0;
    m_answer.reset();
    show_amounts();
}

void FoodDialog::close()
{
    m_open = false;
    m_held = 0;
}

void FoodDialog::show_amounts()
{
    const auto show = [&](uint32_t id, std::string text) {
        if (const ui::Element* e = m_view->find(id)) m_view->set_text(e, std::move(text));
    };
    show(kFoodUnits, std::format("{}", m_order.units));
    show(kFoodCost, std::format("§{}", m_order.food_cost()));
    show(kDelivery, std::format("§{}", m_order.delivery));
    show(kTotal, std::format("§{}", m_order.total_cost()));
}

void FoodDialog::draw(int width, int height)
{
    if (!m_open || !m_view) return;
    const ui::Element* root = m_view->root();
    if (!root) return;
    if (const auto now = std::chrono::steady_clock::now(); m_held && now >= m_repeat) {
        m_repeat = now + kRepeat;
        m_order.change(m_held);
        show_amounts();
    }
    // In the middle of the screen, as the game puts its dialogs.
    const float x = std::floor((static_cast<float>(width) - root->area.w) / 2);
    const float y = std::floor((static_cast<float>(height) - root->area.h) / 2);
    m_view->set_offset(x, y);
    m_view->draw_at(x, y);
    const ui::Element* box = m_view->find(kGaugeBox);
    const ui::Element* gauge = m_view->find(kGauge);
    if (!m_gauge || !box || !gauge) return;
    const float w = static_cast<float>(m_gauge->width()), h = static_cast<float>(m_gauge->height());
    const float level = std::round(h * m_order.fill());
    if (level <= 0) return;
    const gfx::FRect part{0, h - level, w, level};
    m_renderer->draw(*m_gauge, &part, {x + box->area.x + gauge->area.x, y + box->area.y + gauge->area.y + h - level, w, level});
}

void FoodDialog::mouse_move(float x, float y)
{
    if (m_open) m_view->on_mouse_move(x, y);
}

void FoodDialog::mouse_down(float x, float y)
{
    if (!m_open) return;
    m_view->on_mouse_move(x, y);
    m_view->on_mouse_down(x, y);
    // The arrows count as they're pressed, and go on while they're held.
    const ui::Element* e = m_view->hovered();
    m_held = e && e->id == kMore ? 1 : e && e->id == kLess ? -1 : 0;
    if (!m_held) return;
    m_repeat = std::chrono::steady_clock::now() + kFirstRepeat;
    m_order.change(m_held);
    show_amounts();
}

void FoodDialog::mouse_up(float x, float y)
{
    if (!m_open) return;
    m_held = 0;
    if (!m_view->on_mouse_up(x, y)) return;
    const ui::Element* b = m_view->clicked();
    if (b && b->id == kOk) accept();
    else if (b && b->id == kCancel) cancel();
}

void FoodDialog::accept()
{
    m_answer = m_order.units;
    close();
}

void FoodDialog::cancel()
{
    m_answer = -1;
    close();
}

std::string FoodDialog::tooltip() const
{
    if (!m_open) return {};
    if (const ui::Element* e = m_view->hovered()) return std::string(e->get("tiptext").value_or(""));
    return {};
}

std::optional<int> FoodDialog::take_answer()
{
    return std::exchange(m_answer, std::nullopt);
}

} // namespace genie
