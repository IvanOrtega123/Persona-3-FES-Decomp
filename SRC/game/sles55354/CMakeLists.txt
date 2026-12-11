# Bindings specific to the SLES-55354 executable (Europe). Game layer: may use the compatibility
# libraries, never the other way round.
add_library(p3fes_game_sles55354 STATIC src/sles55354_hle.cpp src/sles55354_decomp.cpp src/sles55354_port.cpp)
target_include_directories(p3fes_game_sles55354 PUBLIC include PRIVATE src)
target_link_libraries(p3fes_game_sles55354 PUBLIC p3fes_hle p3fes_game_decomp p3fes_game_port p3fes_libmc2 p3fes_libsdr p3fes_sk p3fes_sofdec PRIVATE p3fes_warnings)
