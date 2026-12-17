#include "app/application.h"

// SDL_main.h supplies the platform entry point (WinMain on Windows, since genie
// is a GUI-subsystem exe) and forwards to main() below.
#include <SDL3/SDL_main.h>

int main(int argc, char** argv)
{
    genie::Application app;
    return app.run(genie::parse_command_line(argc, argv));
}
