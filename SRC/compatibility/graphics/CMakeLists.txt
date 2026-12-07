# GS compatibility (docs/graphics-compatibility.md). PS2-specific, not game-specific, no platform code.
add_library(p3fes_gs STATIC src/gs_privileged.cpp src/gs_memory.cpp src/gs_core.cpp src/gif.cpp src/vif.cpp src/gs_image.cpp src/gs_raster.cpp src/gs_gpu.cpp)
target_include_directories(p3fes_gs PUBLIC include PRIVATE src)
target_link_libraries(p3fes_gs PUBLIC p3fes_ee_kernel p3fes_guest_memory p3fes_dmac p3fes_vu PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_gs_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_gs_privileged.cpp
                                  tests/test_gs_memory.cpp tests/test_gif.cpp tests/test_vif.cpp tests/test_raster.cpp)
    target_include_directories(p3fes_gs_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_gs_tests PRIVATE p3fes_gs p3fes_warnings)
    add_test(NAME compatibility.graphics COMMAND p3fes_gs_tests)
endif()
