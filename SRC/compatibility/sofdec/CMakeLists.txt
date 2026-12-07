# Native replacement of CRI Sofdec's movie player API (mwPly) on the EE (docs/video-playback.md).
# Decoding is engine/video's; no game addresses here.
add_library(p3fes_sofdec STATIC src/mw_player.cpp)
target_include_directories(p3fes_sofdec PUBLIC include PRIVATE src)
target_link_libraries(p3fes_sofdec PUBLIC p3fes_hle p3fes_video p3fes_sound PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_sofdec_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_mw_player.cpp)
    target_include_directories(p3fes_sofdec_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_sofdec_tests PRIVATE p3fes_sofdec p3fes_warnings)
    add_test(NAME compatibility.sofdec COMMAND p3fes_sofdec_tests)
endif()
