# EE DMA controller compatibility (docs/dma.md). PS2-specific, not game-specific, no platform code.
add_library(p3fes_dmac STATIC src/dmac.cpp src/channels.cpp)
target_include_directories(p3fes_dmac PUBLIC include)
target_link_libraries(p3fes_dmac PUBLIC p3fes_guest_memory PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_dmac_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_dmac.cpp tests/test_channels.cpp)
    target_include_directories(p3fes_dmac_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_dmac_tests PRIVATE p3fes_dmac p3fes_warnings)
    add_test(NAME compatibility.dmac COMMAND p3fes_dmac_tests)
endif()
