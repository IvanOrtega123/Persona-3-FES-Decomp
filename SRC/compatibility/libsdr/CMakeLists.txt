# Native replacement for the EE sound remote library (docs/sound-replacement.md). The addresses it
# is bound to live in game/.
add_library(p3fes_libsdr STATIC src/libsdr.cpp)
target_include_directories(p3fes_libsdr PUBLIC include PRIVATE src)
target_link_libraries(p3fes_libsdr PUBLIC p3fes_hle p3fes_audio PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_libsdr_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_libsdr.cpp
                   ${PROJECT_SOURCE_DIR}/compatibility/audio/tests/test_libsd.cpp ${PROJECT_SOURCE_DIR}/compatibility/audio/tests/test_spu2.cpp)
    target_include_directories(p3fes_libsdr_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_libsdr_tests PRIVATE p3fes_libsdr p3fes_warnings)
    add_test(NAME compatibility.libsdr COMMAND p3fes_libsdr_tests)
endif()
