add_executable(genie_tests test_main.cpp test_config.cpp test_content.cpp)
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
endif()
