#pragma once

#include <string>

struct SDL_Window;
struct SDL_GLContextState;

namespace genie {

struct WindowConfig;

class Window {
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool create(const std::string& title, const WindowConfig& config, std::string& error);
    void destroy();

    SDL_Window* handle() const { return m_window; }
    // Pixel size of the drawable area (differs from window size on high-DPI displays).
    void drawable_size(int& w, int& h) const;
    void swap();
    int width() const { return m_width; }
    int height() const { return m_height; }
    void on_resized(int width, int height);

private:
    SDL_Window* m_window = nullptr;
    SDL_GLContextState* m_gl = nullptr;
    int m_width = 0;
    int m_height = 0;
};

} // namespace genie
