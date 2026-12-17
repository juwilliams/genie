#pragma once

#include "content/resource_index.h"
#include "core/config.h"
#include "platform/window.h"

#include <filesystem>

namespace genie {

struct LaunchOptions {
    std::filesystem::path config_path = "config.json";
    // Exit after this many frames (0 = run until closed). Used for smoke tests.
    int max_frames = 0;
};

class Application {
public:
    // Returns a process exit code.
    int run(const LaunchOptions& options);

private:
    bool init(const LaunchOptions& options);
    void load_content();
    void shutdown();
    void main_loop(int max_frames);

    Config m_config;
    Window m_window;
    ResourceIndex m_resources;
    bool m_sdl_initialized = false;
};

LaunchOptions parse_command_line(int argc, char** argv);

} // namespace genie
