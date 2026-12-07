# Native movie decoding (docs/video-playback.md): MPEG program stream demultiplexer and
# MPEG-1/MPEG-2 video decoder, written from the ISO standards. No game knowledge here.
add_library(p3fes_video STATIC src/program_stream.cpp src/mpeg_video.cpp)
target_include_directories(p3fes_video PUBLIC include PRIVATE src)
target_link_libraries(p3fes_video PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_video_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_program_stream.cpp tests/test_mpeg_video.cpp)
    target_include_directories(p3fes_video_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_video_tests PRIVATE p3fes_video p3fes_warnings)
    add_test(NAME engine.video COMMAND p3fes_video_tests)
endif()
