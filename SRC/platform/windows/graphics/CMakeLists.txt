# Windows graphics backend: a Win32 window presenting frames through Direct3D 11. Only
# Windows-specific code lives under platform/windows.
#
# The HLSL shaders (shaders/) are compiled here, at build time, by the Windows SDK's fxc, and the
# bytecode is embedded in the executable as C arrays: the program compiles nothing at run time and
# needs neither a shader cache nor the D3DCompiler DLL.
find_program(P3FES_FXC NAMES fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64" DOC "Windows SDK HLSL compiler (fxc.exe)" REQUIRED)

set(P3FES_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(P3FES_SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${P3FES_SHADER_OUT})
set(P3FES_SHADER_HEADERS)

# p3fes_hlsl(<array name> <source> <profile> <entry> <optimisation flag> [defines...])
# writes shaders/<array name>.h declaring `const BYTE <array name>[]`.
function(p3fes_hlsl name source profile entry opt)
    set(defines)
    foreach(d IN LISTS ARGN)
        list(APPEND defines /D ${d})
    endforeach()
    set(out ${P3FES_SHADER_OUT}/${name}.h)
    add_custom_command(
        OUTPUT ${out}
        COMMAND ${P3FES_FXC} /nologo /T ${profile} /E ${entry} ${opt} ${defines} /Vn ${name} /Fh ${out}
                ${P3FES_SHADER_DIR}/${source}
        DEPENDS ${P3FES_SHADER_DIR}/${source} ${P3FES_SHADER_DIR}/gs_common.hlsli
        COMMENT "fxc ${source} -> ${name}"
        VERBATIM)
    set(P3FES_SHADER_HEADERS ${P3FES_SHADER_HEADERS} ${out} PARENT_SCOPE)
endfunction()

# Same optimisation as the former run-time D3DCompile calls: level 3 for the GS, default for the
# window's presenter.
p3fes_hlsl(kGsUploadCs gs_upload.hlsl cs_5_0 main /O3)
p3fes_hlsl(kGsCopyCs gs_copy.hlsl cs_5_0 main /O3)
p3fes_hlsl(kGsClutCs gs_clut.hlsl cs_5_0 main /O3)
p3fes_hlsl(kGsVs gs_vertex.hlsl vs_5_0 main /O3)
p3fes_hlsl(kGsPs gs_pixel.hlsl ps_5_0 main /O3)
p3fes_hlsl(kGsPsDouble gs_pixel.hlsl ps_5_0 main /O3 USE_DOUBLE=1)
p3fes_hlsl(kGsPsRov gs_pixel.hlsl ps_5_0 main /O3 USE_ROV=1)
p3fes_hlsl(kGsPsRovDouble gs_pixel.hlsl ps_5_0 main /O3 USE_ROV=1 USE_DOUBLE=1)
p3fes_hlsl(kPresentVs present.hlsl vs_4_0 vs /O1)
p3fes_hlsl(kPresentPs present.hlsl ps_4_0 ps /O1)

add_library(p3fes_platform_graphics STATIC src/d3d11_presenter.cpp src/d3d11_gs.cpp ${P3FES_SHADER_HEADERS})
target_include_directories(p3fes_platform_graphics PUBLIC include PRIVATE src ${P3FES_SHADER_OUT})
target_link_libraries(p3fes_platform_graphics PUBLIC p3fes_render p3fes_gs PRIVATE p3fes_warnings d3d11 dxgi user32)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_platform_graphics_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_d3d11_gs.cpp)
    target_include_directories(p3fes_platform_graphics_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_platform_graphics_tests PRIVATE p3fes_platform_graphics p3fes_warnings)
    add_test(NAME platform.windows.graphics COMMAND p3fes_platform_graphics_tests)
endif()
