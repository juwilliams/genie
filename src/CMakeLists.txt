# Core engine library: everything except the executable entry point,
# so tests and future tools can link against it.
add_library(genie_core STATIC
    core/log.cpp
    core/config.cpp
    platform/window.cpp
    platform/audio_mixer.cpp
    app/application.cpp
    app/live_hud.cpp
    app/family_tree_popup.cpp
    app/food_dialog.cpp
    app/question_dialog.cpp
    app/wants_panel.cpp
    app/sim_wants.cpp
    app/sim_notices.cpp
    app/notification_tray.cpp
    app/socials.cpp
    content/wants.cpp
    content/privacy.cpp
    app/neighborhood_hud.cpp
    app/menu_screens.cpp
    app/sound_system.cpp
    app/ambience.cpp
    app/ambience_probe.cpp
    content/ambience.cpp
    content/refpack.cpp
    content/dbpf.cpp
    content/file_pool.cpp
    content/resource_index.cpp
    content/game_install.cpp
    content/string_table.cpp
    content/music_titles.cpp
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
    gfx/particle_renderer.cpp
    gfx/lot_terrain_renderer.cpp
    gfx/lamps.cpp
    gfx/lighting.cpp
    content/terrain.cpp
    content/property_set.cpp
    content/scenegraph.cpp
    content/model.cpp
    content/effects.cpp
    content/neighborhood_decorations.cpp
    content/lot.cpp
    content/empty_lots.cpp
    content/neighborhood_catalog.cpp
    content/neighborhood_households.cpp
    content/reia.cpp
    content/lot_architecture.cpp
    content/lot_object.cpp
    content/lot_openings.cpp
    content/lot_roof.cpp
    content/hash.cpp
    content/dxt.cpp
    content/scenegraph_texture.cpp
    content/sim.cpp
    content/sim_animation.cpp
    content/lot_fences.cpp
    content/lot_terrain.cpp
    content/lot_walkmap.cpp
    content/object_interactions.cpp
    content/behavior.cpp
    content/object_state.cpp
    content/family_ties.cpp
    content/buy_catalog.cpp
    content/lot_editing.cpp
    content/simantics.cpp
    content/audio.cpp
    content/movie.cpp
    app/broadcasts.cpp
    app/neighborhood_view.cpp
    app/animation_lab.cpp
    app/catalog_sweep.cpp
    app/interaction_sweep.cpp
    content/cas_catalog.cpp
    app/create_a_sim.cpp
    app/camera_rig.cpp
    app/lot_levels.cpp
    app/lot_previews.cpp
    app/lot_mirrors.cpp
    app/privacy_mosaic.cpp
    app/lot_plumbobs.cpp
    app/lot_placement.cpp
    app/hood_decorations.cpp
    app/hood_effects.cpp
    app/effects_player.cpp
    app/neighborhood_hud_decorations.cpp
    app/neighborhood_hud_lots.cpp
    app/lot_residents.cpp
    app/lot_state.cpp
    app/catalog_thumbnails.cpp
    app/pie_menu.cpp
    app/action_queue.cpp
    app/action_queue_hud.cpp
    app/pie_head.cpp
    app/buy_mode.cpp
    app/buy_slots.cpp
    app/build_mode.cpp
    app/options_pages.cpp
    app/cursors.cpp
    app/view_cursor.cpp
    content/cursor_file.cpp
)
add_library(genie::core ALIAS genie_core)

target_include_directories(genie_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(genie_core SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/thirdparty/stb ${PROJECT_SOURCE_DIR}/thirdparty/minimp3)
target_link_libraries(genie_core PUBLIC SDL3::SDL3 nlohmann_json::nlohmann_json)
target_link_libraries(genie_core PRIVATE genie_speex)
target_compile_definitions(genie_core PUBLIC
    GENIE_VERSION="${PROJECT_VERSION}"
    $<$<PLATFORM_ID:Windows>:NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE>
)

if(MSVC)
    # (/bigobj: neighborhood_view.cpp has more sections than an object file
    # holds by default.)
    target_compile_options(genie_core PUBLIC /W4 /permissive- /utf-8 /Zc:__cplusplus /MP /bigobj)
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
