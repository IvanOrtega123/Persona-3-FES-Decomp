# Windows graphics backend: a Win32 window presenting frames through Direct3D 11. Only
# Windows-specific code lives under platform/windows.
add_library(p3fes_platform_graphics STATIC src/d3d11_presenter.cpp)
target_include_directories(p3fes_platform_graphics PUBLIC include PRIVATE src)
target_link_libraries(p3fes_platform_graphics PUBLIC p3fes_render PRIVATE p3fes_warnings d3d11 dxgi d3dcompiler user32)
