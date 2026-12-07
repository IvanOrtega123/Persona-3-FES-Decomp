# Native replacement for the EE memory card library (docs/libmc2-replacement.md). PS2 SDK library
# behaviour, not tied to one game; the addresses it is bound to live in game/.
add_library(p3fes_libmc2 STATIC src/folder_card.cpp src/libmc2.cpp)
target_include_directories(p3fes_libmc2 PUBLIC include PRIVATE src)
target_link_libraries(p3fes_libmc2 PUBLIC p3fes_hle PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_libmc2_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_libmc2.cpp
                   ${PROJECT_SOURCE_DIR}/compatibility/hle/tests/test_function_hooks.cpp)
    target_include_directories(p3fes_libmc2_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_libmc2_tests PRIVATE p3fes_libmc2 p3fes_warnings)
    add_test(NAME compatibility.libmc2 COMMAND p3fes_libmc2_tests)
endif()
