# Native audio output (docs/audio-output.md): ADX decoding, the 48 kHz mixer and WAV capture.
# No game knowledge here.
add_library(p3fes_sound STATIC src/adx.cpp src/mixer.cpp)
target_include_directories(p3fes_sound PUBLIC include PRIVATE src)
target_link_libraries(p3fes_sound PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_sound_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_adx.cpp tests/test_mixer.cpp)
    target_include_directories(p3fes_sound_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_sound_tests PRIVATE p3fes_sound p3fes_warnings)
    add_test(NAME engine.sound COMMAND p3fes_sound_tests)
endif()
