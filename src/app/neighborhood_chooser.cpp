#include "app/neighborhood_chooser.h"

#include "content/image.h"
#include "core/log.h"

#include <fstream>
#include <iterator>

namespace genie {
namespace {

constexpr ResourceKey kIconLayout{type_ids::UIScript, 0xA99D8A11, 0x49001018, 0};

// Absolute layout-space rectangle of an element (sum of parent offsets).
ui::Rect absolute_rect(const ui::Element& e)
{
    ui::Rect r = e.area;
    for (const ui::Element* p = e.parent; p; p = p->parent) {
        r.x += p->area.x;
        r.y += p->area.y;
    }
    return r;
}

} // namespace

NeighborhoodChooser::NeighborhoodChooser(gfx::Renderer2D* renderer, const ResourceIndex& resources, ui::Font* font,
    const ui::FontStyles* styles)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_font(font)
    , m_styles(styles)
{
}

size_t NeighborhoodChooser::page_count() const { return m_hoods.empty() ? 1 : (m_hoods.size() + kIcons - 1) / kIcons; }

bool NeighborhoodChooser::attach(ui::View& menu, std::vector<Neighborhood> hoods, std::string& error)
{
    m_menu = &menu;
    m_hoods = std::move(hoods);
    ui::Element* thumbs = menu.find(kThumbsRectId);
    if (!thumbs) {
        error = "main menu has no thumbnail strip element";
        return false;
    }

    for (auto& icon : m_icons) {
        icon = std::make_unique<ui::View>(m_renderer, m_resources);
        if (!icon->load(kIconLayout, error)) return false;
        icon->set_font(m_font, m_styles);
    }

    // Positions are in the menu's drawn coordinates, which put the menu's root at 0,0.
    const ui::Rect strip = absolute_rect(*thumbs);
    const ui::Element* menu_root = thumbs;
    while (menu_root->parent) menu_root = menu_root->parent;
    const float cx = strip.x - menu_root->area.x + strip.w / 2;
    const float cy = strip.y - menu_root->area.y + strip.h / 2;
    const float w = m_icons[0]->width();
    const float h = m_icons[0]->height();
    for (size_t i = 0; i < kIcons; ++i) {
        m_icon_x[i] = cx - w / 2 + (static_cast<float>(i) - 1.0f) * w;
    }
    m_icon_y = cy - h / 2;
    for (size_t i = 0; i < kIcons; ++i) m_icons[i]->set_offset(m_origin_x + m_icon_x[i], m_origin_y + m_icon_y);
    for (auto& video : m_videos) video = std::make_unique<VideoTexture>(m_renderer);

    m_page = 0;
    refresh();
    return true;
}

void NeighborhoodChooser::refresh()
{
    for (size_t i = 0; i < kIcons; ++i) {
        auto& icon = *m_icons[i];
        const size_t index = m_page * kIcons + i;
        if (index >= m_hoods.size()) {
            icon.set_visible(false);
            if (m_videos[i]) m_videos[i]->close();
            continue;
        }
        icon.set_visible(true);
        const Neighborhood& n = m_hoods[index];
        icon.set_caption(kIconNameId, n.name);

        icon.clear_image(kIconThumbnailId);
        std::ifstream in(n.thumbnail_path, std::ios::binary);
        if (in) {
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
            std::string error;
            if (auto img = decode_image(bytes, error)) {
                icon.set_image(kIconThumbnailId, img->width, img->height, img->rgba);
            } else {
                log::warn("{} thumbnail: {}", n.info.prefix, error);
            }
        }
        // The animated preview plays over the still picture.
        if (m_videos[i]) {
            auto reia = n.package_path;
            reia.replace_extension(".reia");
            if (m_videos[i]->open(reia)) icon.clear_image(kIconThumbnailId);
        }
    }
    // Paging buttons only when there is more than one page.
    if (m_menu) {
        if (auto* prev = m_menu->find(kPrevButtonId)) prev->set("winflag_enabled", m_page > 0 ? "yes" : "no");
        if (auto* next = m_menu->find(kNextButtonId)) next->set("winflag_enabled", m_page + 1 < page_count() ? "yes" : "no");
    }
}

void NeighborhoodChooser::update(double dt)
{
    for (auto& video : m_videos) {
        if (video) video->update(dt);
    }
}

void NeighborhoodChooser::set_origin(float x, float y)
{
    m_origin_x = x;
    m_origin_y = y;
    for (size_t i = 0; i < kIcons; ++i) {
        if (m_icons[i]) m_icons[i]->set_offset(m_origin_x + m_icon_x[i], m_origin_y + m_icon_y);
    }
}

void NeighborhoodChooser::draw()
{
    for (size_t i = 0; i < kIcons; ++i) {
        const float x = m_origin_x + m_icon_x[i], y = m_origin_y + m_icon_y;
        // The video first, in the tile's picture frame, so the frame's edge is drawn over it.
        const ui::Element* thumb = m_icons[i]->visible() && m_videos[i] && m_videos[i]->texture() ? m_icons[i]->find(kIconThumbnailId) : nullptr;
        if (thumb) {
            ui::Rect r = absolute_rect(*thumb);
            const ui::Element* root = thumb;
            while (root->parent) root = root->parent;
            r.x -= root->area.x;
            r.y -= root->area.y;
            m_renderer->draw(*m_videos[i]->texture(), nullptr, {x + r.x, y + r.y, r.w, r.h});
        }
        m_icons[i]->draw_at(x, y);
    }
}

void NeighborhoodChooser::on_mouse_move(float x, float y)
{
    for (auto& icon : m_icons) icon->on_mouse_move(x, y);
}

void NeighborhoodChooser::on_mouse_down(float x, float y)
{
    for (auto& icon : m_icons) icon->on_mouse_down(x, y);
}

const Neighborhood* NeighborhoodChooser::on_mouse_up(float x, float y)
{
    const Neighborhood* clicked = nullptr;
    for (size_t i = 0; i < kIcons; ++i) {
        if (m_icons[i]->on_mouse_up(x, y) == kIconButtonId) {
            const size_t index = m_page * kIcons + i;
            if (index < m_hoods.size()) clicked = &m_hoods[index];
        }
    }
    return clicked;
}

bool NeighborhoodChooser::on_menu_button(uint32_t id)
{
    if (id == kPrevButtonId && m_page > 0) {
        --m_page;
        refresh();
        return true;
    }
    if (id == kNextButtonId && m_page + 1 < page_count()) {
        ++m_page;
        refresh();
        return true;
    }
    return false;
}

} // namespace genie
