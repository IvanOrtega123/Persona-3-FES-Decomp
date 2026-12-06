# Compiler components. Nothing here may depend on Persona-specific code (AGENTS.md section 4).
add_library(p3fes_mips STATIC
    mips-decoder/src/decoder.cpp
    mips-decoder/src/format.cpp)
target_include_directories(p3fes_mips PUBLIC mips-decoder/include)
target_link_libraries(p3fes_mips PRIVATE p3fes_warnings)

add_library(p3fes_funcanalysis STATIC
    function-analysis/src/function_discovery.cpp
    function-analysis/src/syscall_census.cpp
    function-analysis/src/segments.cpp)
target_include_directories(p3fes_funcanalysis PUBLIC function-analysis/include)
target_link_libraries(p3fes_funcanalysis PUBLIC p3fes_mips PRIVATE p3fes_warnings)
