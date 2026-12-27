add_executable(genie_tests test_main.cpp test_config.cpp test_content.cpp test_ui_script.cpp test_textures.cpp test_scenegraph.cpp test_live.cpp test_simantics.cpp test_audio.cpp test_camera.cpp test_install.cpp test_cas.cpp test_render.cpp test_reia.cpp test_pie_menu.cpp test_build.cpp test_ambience.cpp test_options.cpp test_cursors.cpp test_action_queue.cpp test_wants.cpp test_privacy.cpp test_empty_lots.cpp test_hood_decorations.cpp test_effects.cpp test_family_ties.cpp test_notifications.cpp test_food_dialog.cpp test_question_dialog.cpp test_broadcasts.cpp)
target_link_libraries(genie_tests PRIVATE genie::core)
add_test(NAME genie_tests COMMAND genie_tests)

# Integration test against a real install. Set GENIE_GAME_DATA (environment or
# CMake cache) to the game folder to enable it; nothing from the game is stored in the repo.
set(GENIE_GAME_DATA "$ENV{GENIE_GAME_DATA}" CACHE PATH "Sims 2 install folder for integration tests")
if(GENIE_GAME_DATA)
    add_test(NAME verify_ui_package COMMAND genie-pkg verify "${GENIE_GAME_DATA}/TSData/Res/UI/ui.package")
    add_test(NAME verify_text_packages COMMAND genie-pkg strings "${GENIE_GAME_DATA}/TSData/Res/Text")
    add_test(NAME decode_ui_images COMMAND genie-pkg images "${GENIE_GAME_DATA}/TSData/Res/UI/ui.package")
    add_test(NAME verify_all_packages COMMAND genie-pkg verify "${GENIE_GAME_DATA}/TSData/Res")
    set_tests_properties(verify_all_packages PROPERTIES TIMEOUT 1800)
    add_test(NAME parse_scenegraph COMMAND genie-pkg scenegraph "${GENIE_GAME_DATA}/TSData/Res/Sims3D")
    add_test(NAME load_n001_decorations COMMAND genie-pkg hood "${GENIE_GAME_DATA}" N001)
endif()
