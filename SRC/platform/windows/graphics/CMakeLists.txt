# Windows graphics backend: a Win32 window presenting frames through Direct3D 11. Only
# Windows-specific code lives under platform/windows.
add_library(p3fes_platform_graphics STATIC src/d3d11_presenter.cpp src/d3d11_gs.cpp)
target_include_directories(p3fes_platform_graphics PUBLIC include PRIVATE src)
target_link_libraries(p3fes_platform_graphics PUBLIC p3fes_render p3fes_gs PRIVATE p3fes_warnings d3d11 dxgi d3dcompiler user32)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_platform_graphics_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_d3d11_gs.cpp)
    target_include_directories(p3fes_platform_graphics_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_platform_graphics_tests PRIVATE p3fes_platform_graphics p3fes_warnings)
    add_test(NAME platform.windows.graphics COMMAND p3fes_platform_graphics_tests)
endif()
