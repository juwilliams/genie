// Live mode's action queue: the picked Sim's actions as a row of bubbles
// along the top of the screen from its left corner, as the game shows them. What the Sim is doing now
// comes first, then what it's been told to do (or means to do of its own
// accord) in turn, each a picture of the object or the Sim it's with in a
// rounded frame. A click cancels one (a red cross while it winds down), and
// the mouse over one shows its name.

#include "app/live_hud.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <cmath>

namespace genie {

namespace {

constexpr float kQueueLeft = 10, kQueueTop = 10;
constexpr float kBubbleSize = 48, kQueueGap = 6;
constexpr float kPopInPlaces = 4.5f;   // how far past the end a new action pops in, in bubbles
constexpr double kPopTime = 0.18;      // seconds to grow to full size
constexpr double kSlideTime = 0.6;     // seconds to slide into place

double now_seconds()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Eases into place: fast at first, slowing to a stop.
float ease_out(double t)
{
    const double u = 1 - std::clamp(t, 0.0, 1.0);
    return static_cast<float>(1 - u * u * u);
}

// A small overshoot as a bubble pops in.
float pop_scale(double t)
{
    if (t >= 1) return 1;
    const double u = std::clamp(t, 0.0, 1.0) - 1;
    constexpr double s = 2.2;
    return static_cast<float>(1 + u * u * ((s + 1) * u + s));
}
constexpr int kPictureSize = 64; // pixels the pictures are made at

struct Rgb {
    float r, g, b;
};

Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

void put(std::vector<uint8_t>& rgba, int i, Rgb c, float alpha)
{
    uint8_t* p = &rgba[static_cast<size_t>(i) * 4];
    p[0] = static_cast<uint8_t>(std::clamp(c.r, 0.0f, 255.0f));
    p[1] = static_cast<uint8_t>(std::clamp(c.g, 0.0f, 255.0f));
    p[2] = static_cast<uint8_t>(std::clamp(c.b, 0.0f, 255.0f));
    p[3] = static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
}

// How far (pixels) a point is outside a rounded square filling an n x n
// picture (negative inside).
float rounded_square_distance(float x, float y, float n, float radius)
{
    const float half = n / 2 - 1;
    const float qx = std::abs(x - n / 2) - (half - radius), qy = std::abs(y - n / 2) - (half - radius);
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0f) - radius;
}

// The frame each action sits in: a rounded square, a deep blue rim around a
// pale blue face lit from above, as the game's.
std::vector<uint8_t> frame_picture(int n)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(n) * n * 4, 0);
    const float radius = static_cast<float>(n) * 0.2f;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float d = rounded_square_distance(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, static_cast<float>(n), radius);
            if (d > 0.5f) continue;
            const float t = static_cast<float>(y) / static_cast<float>(n - 1);
            Rgb c;
            if (d > -3.0f) c = mix({70, 128, 176}, {28, 70, 118}, t);         // rim
            else if (d > -4.2f) c = mix({235, 247, 255}, {170, 210, 236}, t); // its inner edge, catching the light
            else c = mix({206, 232, 248}, {128, 182, 220}, t);               // face
            put(rgba, y * n + x, c, 0.5f - d);
        }
    }
    return rgba;
}

// A red cross over an action that's been cancelled.
std::vector<uint8_t> cancel_picture(int n)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(n) * n * 4, 0);
    const float m = static_cast<float>(n) * 0.22f, w = static_cast<float>(n) * 0.09f;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            if (px < m - w || py < m - w || px > static_cast<float>(n) - m + w || py > static_cast<float>(n) - m + w) continue;
            const float d = std::min(std::abs(px - py), std::abs(px + py - static_cast<float>(n))) / 1.41421356f;
            if (d < w) put(rgba, y * n + x, {225, 32, 24}, 1.0f);
            else if (d < w + 2) put(rgba, y * n + x, {70, 0, 0}, 1.0f - (d - w) / 2 * 0.5f);
        }
    }
    return rgba;
}

// Go Here's picture: an arrow down onto a floor tile.
std::vector<uint8_t> walk_picture(int n)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(n) * n * 4, 0);
    const float s = static_cast<float>(n) / 64.0f;
    auto tile = [&](float x, float y, float grow) { return std::abs(x - 32) / (26 + grow * 2) + std::abs(y - 45) / (12 + grow) <= 1; };
    auto arrow = [&](float x, float y, float grow) {
        const float dx = std::abs(x - 32);
        if (y >= 8 - grow && y <= 30 && dx <= 4 + grow) return true;          // shaft
        return y >= 26 - grow && y <= 42 + grow && dx <= (42 + grow - y) * 0.85f; // head
    };
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / s, py = (static_cast<float>(y) + 0.5f) / s;
            const int i = y * n + x;
            if (arrow(px, py, 0)) put(rgba, i, {250, 250, 245}, 1);
            else if (arrow(px, py, 2)) put(rgba, i, {30, 60, 30}, 1);
            else if (tile(px, py, 0)) put(rgba, i, mix({132, 206, 92}, {70, 150, 52}, (py - 33) / 24), 1);
            else if (tile(px, py, 1.5f)) put(rgba, i, {32, 76, 28}, 1);
        }
    }
    return rgba;
}

} // namespace

void LiveHud::update_queue()
{
    if (!m_queue_frame) {
        const int n = kPictureSize;
        m_queue_frame = m_renderer->create_texture(n, n, frame_picture(n).data());
        m_queue_cancel = m_renderer->create_texture(n, n, cancel_picture(n).data());
        m_queue_walk = m_renderer->create_texture(n, n, walk_picture(n).data());
    }
    // The objects' pictures are drawn here, between frames (two a frame at most).
    int made = 0;
    for (const auto& a : m_info.queue) {
        if (a.model.empty() || m_queue_models.contains(a.model) || m_queue_models_failed.contains(a.model) || made >= 2) continue;
        ++made;
        BuyItem item;
        item.kind = BuyItem::Kind::Object;
        item.model = a.model;
        std::vector<uint8_t> rgba;
        if (m_thumbnailer && m_thumbnailer(item, kPictureSize, rgba) && rgba.size() == static_cast<size_t>(kPictureSize) * kPictureSize * 4) {
            m_queue_models[a.model] = m_renderer->create_texture(kPictureSize, kPictureSize, rgba.data());
        } else {
            m_queue_models_failed.insert(a.model);
        }
    }
    if (m_queue_hover >= static_cast<int>(m_info.queue.size())) m_queue_hover = -1;
}

const gfx::Texture* LiveHud::queue_picture(const NeighborhoodView::HudInfo::Action& action)
{
    if (action.walk) return m_queue_walk.get();
    if (!action.character.empty()) {
        auto it = m_queue_portraits.find(action.character);
        if (it == m_queue_portraits.end()) {
            std::unique_ptr<gfx::Texture> texture;
            if (const Portrait* p = portrait(action.character); p && p->width > 0) {
                texture = m_renderer->create_texture(p->width, p->height, p->rgba.data());
            }
            it = m_queue_portraits.emplace(action.character, std::move(texture)).first;
        }
        return it->second.get();
    }
    if (auto it = m_queue_models.find(action.model); it != m_queue_models.end()) return it->second.get();
    return nullptr;
}

int LiveHud::queue_at(float x, float y) const
{
    for (size_t i = 0; i < m_queue_boxes.size(); ++i) {
        const gfx::FRect& b = m_queue_boxes[i];
        if (x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h) return static_cast<int>(i);
    }
    return -1;
}

void LiveHud::draw_queue()
{
    m_queue_boxes.clear();
    // Live mode only, for the picked Sim.
    if (m_mode != Mode::Live || m_options_open || !m_info.sim || !m_queue_frame) {
        m_queue_slots.clear();
        return;
    }
    const double now = now_seconds();
    const float step = kBubbleSize + kQueueGap;
    // Follow each action from last frame by what it is, in order; the new ones
    // pop in past the end of the row as it stood.
    std::vector<QueueSlot> slots;
    size_t from = 0;
    for (const auto& a : m_info.queue) {
        const std::string key = std::format("{}|{}|{}|{}", a.name, a.model, a.character.string(), a.walk);
        size_t found = from;
        while (found < m_queue_slots.size() && m_queue_slots[found].key != key) ++found;
        if (found < m_queue_slots.size()) {
            slots.push_back(m_queue_slots[found]);
            from = found + 1;
        } else {
            QueueSlot fresh;
            fresh.key = key;
            fresh.born = now;
            slots.push_back(fresh);
        }
    }
    for (size_t i = 0; i < slots.size(); ++i) {
        QueueSlot& slot = slots[i];
        const float target = kQueueLeft + static_cast<float>(i) * step;
        if (slot.born == now) {
            // Pops in a few bubbles past the last one in the row (where it will sit).
            slot.x = slot.from_x = target + kPopInPlaces * step;
            slot.slide_start = now;
        } else if (std::abs(slot.x - target) > 0.5f && slot.slide_start + kSlideTime <= now) {
            // Its place moved (one ahead was done): slide there.
            slot.from_x = slot.x;
            slot.slide_start = now;
        }
        // The slide begins once it has popped in.
        const double t = (now - slot.slide_start - (slot.born == slot.slide_start ? kPopTime : 0)) / kSlideTime;
        slot.x = t <= 0 ? slot.from_x : slot.from_x + (target - slot.from_x) * ease_out(t);
        if (t >= 1) slot.x = target;
    }
    m_queue_slots = std::move(slots);

    for (size_t i = 0; i < m_info.queue.size(); ++i) {
        const auto& a = m_info.queue[i];
        const QueueSlot& slot = m_queue_slots[i];
        const float scale = pop_scale((now - slot.born) / kPopTime);
        const float size = kBubbleSize * scale;
        const float x = slot.x + (kBubbleSize - size) / 2, y = kQueueTop + (kBubbleSize - size) / 2;
        const gfx::FRect box{x, y, size, size};
        m_queue_boxes.push_back({slot.x, kQueueTop, kBubbleSize, kBubbleSize});
        if (size < 1) continue;
        const bool lit = static_cast<int>(i) == m_queue_hover;
        const uint8_t shade = lit ? 255 : 228;
        m_renderer->draw(*m_queue_frame, nullptr, box, {shade, shade, shade, 255});
        if (const gfx::Texture* picture = queue_picture(a)) {
            const float inset = size * 0.12f;
            // Keep the picture's shape (portraits aren't always square).
            float pw = size - inset * 2, ph = pw;
            if (picture->width() > picture->height()) ph = pw * static_cast<float>(picture->height()) / static_cast<float>(picture->width());
            else if (picture->height() > picture->width()) pw = ph * static_cast<float>(picture->width()) / static_cast<float>(picture->height());
            m_renderer->draw(*picture, nullptr, {x + (size - pw) / 2, y + (size - ph) / 2, pw, ph});
        }
        if (a.cancelled) m_renderer->draw(*m_queue_cancel, nullptr, box);
    }
}

} // namespace genie
