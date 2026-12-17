#include "platform/window.h"

#include "core/config.h"
#include "core/log.h"

#include <SDL3/SDL.h>

namespace genie {

Window::~Window() { destroy(); }

bool Window::create(const std::string& title, const WindowConfig& config, std::string& error)
{
    // The OpenGL 4.5 context and SDL_WINDOW_OPENGL flag are added with the renderer in step 3.
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config.fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }

    m_window = SDL_CreateWindow(title.c_str(), config.width, config.height, flags);
    if (!m_window) {
        error = SDL_GetError();
        return false;
    }
    m_width = config.width;
    m_height = config.height;
    log::info("Created window {}x{}{}", m_width, m_height, config.fullscreen ? " (fullscreen)" : "");
    return true;
}

void Window::destroy()
{
    if (m_window) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
    }
}

void Window::on_resized(int width, int height)
{
    m_width = width;
    m_height = height;
    log::debug("Window resized to {}x{}", width, height);
}

} // namespace genie
