#include <string_view>

#include "gfx/gl.h"

#include <SDL3/SDL.h>

namespace genie::gl {

#define GENIE_GL_DEFINE(ret, name, ...) PFN_##name name = nullptr;
GENIE_GL_FUNCS(GENIE_GL_DEFINE)
#undef GENIE_GL_DEFINE

bool load(std::string_view& missing)
{
#define GENIE_GL_LOAD(ret, name, ...)                                                      \
    name = reinterpret_cast<PFN_##name>(SDL_GL_GetProcAddress("gl" #name));               \
    if (!name) {                                                                          \
        missing = "gl" #name;                                                             \
        return false;                                                                     \
    }
    GENIE_GL_FUNCS(GENIE_GL_LOAD)
#undef GENIE_GL_LOAD
    return true;
}

} // namespace genie::gl
