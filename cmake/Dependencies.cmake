include(FetchContent)

# Dependencies are fetched as release tarballs so git is not required.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# SDL3: window, input, audio, timing.
FetchContent_Declare(
    SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.2.28/SDL3-3.2.28.tar.gz
    FIND_PACKAGE_ARGS 3.2 CONFIG
)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)

# nlohmann/json: config file parsing.
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    FIND_PACKAGE_ARGS 3.11 CONFIG
)

FetchContent_MakeAvailable(SDL3 nlohmann_json)
