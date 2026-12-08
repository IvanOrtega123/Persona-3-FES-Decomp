# Native handling of the Standard Kit sound commands (docs/sound-replacement.md). Protocol of the
# SKSOUND/SKHSYNTH/SKSESQ modules; no game addresses here.
add_library(p3fes_sk STATIC src/sound_foundation.cpp src/hardware_synth.cpp src/se_sequencer.cpp src/se_engine.cpp)
target_include_directories(p3fes_sk PUBLIC include PRIVATE src)
target_link_libraries(p3fes_sk PUBLIC p3fes_hle p3fes_audio PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_sk_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_sound_foundation.cpp tests/test_hardware_synth.cpp tests/test_se_sequencer.cpp tests/test_se_engine.cpp)
    target_include_directories(p3fes_sk_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_sk_tests PRIVATE p3fes_sk p3fes_warnings)
    add_test(NAME compatibility.sk COMMAND p3fes_sk_tests)
endif()
