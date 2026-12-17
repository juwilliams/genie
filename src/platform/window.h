#pragma once

#include <string>

struct SDL_Window;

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
    int width() const { return m_width; }
    int height() const { return m_height; }
    void on_resized(int width, int height);

private:
    SDL_Window* m_window = nullptr;
    int m_width = 0;
    int m_height = 0;
};

} // namespace genie
