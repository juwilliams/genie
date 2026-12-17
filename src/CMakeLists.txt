# Core engine library: everything except the executable entry point,
# so tests and future tools can link against it.
add_library(genie_core STATIC
    core/log.cpp
    core/config.cpp
    platform/window.cpp
    app/application.cpp
    content/refpack.cpp
    content/dbpf.cpp
    content/file_pool.cpp
    content/resource_index.cpp
    content/string_table.cpp
    content/image.cpp
    ui/ui_script.cpp
    ui/ui_view.cpp
    ui/font.cpp
    content/neighborhood.cpp
    app/neighborhood_chooser.cpp
    gfx/gl.cpp
    gfx/renderer2d.cpp
    gfx/terrain_renderer.cpp
    gfx/model_renderer.cpp
    content/terrain.cpp
    content/property_set.cpp
    content/scenegraph.cpp
    content/model.cpp
    content/neighborhood_decorations.cpp
    content/lot.cpp
    content/lot_architecture.cpp
    content/lot_object.cpp
    content/hash.cpp
    content/dxt.cpp
    content/scenegraph_texture.cpp
    app/neighborhood_view.cpp
)
add_library(genie::core ALIAS genie_core)

target_include_directories(genie_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(genie_core SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/thirdparty/stb)
target_link_libraries(genie_core PUBLIC SDL3::SDL3 nlohmann_json::nlohmann_json)
target_compile_definitions(genie_core PUBLIC
    GENIE_VERSION="${PROJECT_VERSION}"
    $<$<PLATFORM_ID:Windows>:NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE>
)

if(MSVC)
    target_compile_options(genie_core PUBLIC /W4 /permissive- /utf-8 /Zc:__cplusplus /MP)
else()
    target_compile_options(genie_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

add_executable(genie WIN32 main.cpp)
target_link_libraries(genie PRIVATE genie::core)

# Copy config.example.json next to the exe on first build so it runs from the IDE.
add_custom_command(TARGET genie POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PROJECT_SOURCE_DIR}/config.example.json $<TARGET_FILE_DIR:genie>/config.example.json
)

if(MSVC)
    set_property(DIRECTORY ${PROJECT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT genie)
    set_target_properties(genie PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()

# Command-line package inspector.
add_executable(genie-pkg tools/pkgtool.cpp)
target_link_libraries(genie-pkg PRIVATE genie::core)
