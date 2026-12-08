# Persona 3 FES game code rewritten as readable C++ (docs/native-game-code.md). Region-independent:
# addresses come from the executable's bindings (game/sles55354/src/sles55354_decomp.cpp).
add_library(p3fes_game_decomp STATIC src/g_data.cpp src/dat_calendar.cpp)
target_include_directories(p3fes_game_decomp PUBLIC include PRIVATE src)
target_link_libraries(p3fes_game_decomp PUBLIC p3fes_hle PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_game_decomp_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_decomp.cpp)
    target_include_directories(p3fes_game_decomp_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_game_decomp_tests PRIVATE p3fes_game_decomp p3fes_interpreter p3fes_guest_elf_loader p3fes_warnings)
    add_test(NAME game.decomp COMMAND p3fes_game_decomp_tests)
endif()
