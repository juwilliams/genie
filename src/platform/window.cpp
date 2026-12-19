#include "platform/window.h"

#include "core/config.h"
#include "core/log.h"
#include "gfx/gl.h"

#include <SDL3/SDL.h>

namespace genie {

Window::~Window() { destroy(); }

bool Window::create(const std::string& title, const WindowConfig& config, std::string& error)
{
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_OPENGL;
    if (config.fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }

    m_window = SDL_CreateWindow(title.c_str(), config.width, config.height, flags);
    if (!m_window) {
        error = SDL_GetError();
        return false;
    }
    m_gl = SDL_GL_CreateContext(m_window);
    if (!m_gl) {
        error = std::string("OpenGL 4.5 context: ") + SDL_GetError();
        return false;
    }
    SDL_GL_MakeCurrent(m_window, m_gl);
    if (!SDL_GL_SetSwapInterval(config.vsync ? 1 : 0)) log::warn("Could not turn vsync {}: {}", config.vsync ? "on" : "off", SDL_GetError());
    std::string_view missing;
    if (!gl::load(missing)) {
        error = "OpenGL function missing: " + std::string(missing);
        return false;
    }
    log::info("OpenGL: {} / {} / {}", reinterpret_cast<const char*>(gl::GetString(gl::VERSION)),
        reinterpret_cast<const char*>(gl::GetString(gl::RENDERER)), reinterpret_cast<const char*>(gl::GetString(gl::VENDOR)));
    m_width = config.width;
    m_height = config.height;
    log::info("Created window {}x{}{}", m_width, m_height, config.fullscreen ? " (fullscreen)" : "");
    return true;
}

void Window::destroy()
{
    if (m_gl) {
        SDL_GL_DestroyContext(m_gl);
        m_gl = nullptr;
    }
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

namespace genie {

void Window::drawable_size(int& w, int& h) const
{
    w = m_width;
    h = m_height;
    if (m_window) SDL_GetWindowSizeInPixels(m_window, &w, &h);
}

void Window::swap()
{
    if (m_window) SDL_GL_SwapWindow(m_window);
}

} // namespace genie
