cmake_minimum_required(VERSION 3.24)

project(genie VERSION 0.1.0 LANGUAGES C CXX)

if(CMAKE_BINARY_DIR STREQUAL CMAKE_SOURCE_DIR)
    message(FATAL_ERROR "In-source builds are not supported. Use a preset, e.g. `cmake --preset windows-x64-debug`.")
endif()

# Genie is 64-bit only.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Genie only supports 64-bit builds (detected ${CMAKE_SIZEOF_VOID_P}-byte pointers).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# MSVC's RelWithDebInfo only inlines functions marked inline (/Ob1), which
# leaves small helpers (vector access, math) as calls in every loop; inline
# as a Release build does, and keep the debug info.
if(MSVC)
    string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
    string(REPLACE "/Ob1" "/Ob2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

option(GENIE_BUILD_TESTS "Build genie unit tests" ON)

include(cmake/Dependencies.cmake)

add_subdirectory(thirdparty/speex)
add_subdirectory(src)

if(GENIE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
