# Windows input backend (XInput + keyboard). Only Windows-specific code lives under platform/windows.
add_library(p3fes_platform_input STATIC src/windows_input.cpp)
target_include_directories(p3fes_platform_input PUBLIC include PRIVATE src)
target_link_libraries(p3fes_platform_input PUBLIC p3fes_input PRIVATE p3fes_warnings xinput user32)
