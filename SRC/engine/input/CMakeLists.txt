# Host input and its mapping to the DualShock 2 (docs/input.md). No platform code, no game knowledge.
add_library(p3fes_input STATIC src/dualshock2.cpp)
target_include_directories(p3fes_input PUBLIC include PRIVATE src)
target_link_libraries(p3fes_input PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_input_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_dualshock2.cpp)
    target_include_directories(p3fes_input_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_input_tests PRIVATE p3fes_input p3fes_warnings)
    add_test(NAME engine.input COMMAND p3fes_input_tests)
endif()
