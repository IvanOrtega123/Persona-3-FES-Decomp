# Windows audio output backend (WASAPI). Only Windows-specific code lives under platform/windows.
add_library(p3fes_platform_audio STATIC src/wasapi_output.cpp)
target_include_directories(p3fes_platform_audio PUBLIC include PRIVATE src)
target_link_libraries(p3fes_platform_audio PUBLIC p3fes_sound PRIVATE p3fes_warnings ole32)
