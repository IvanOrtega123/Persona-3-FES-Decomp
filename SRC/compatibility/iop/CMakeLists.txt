# IOP high-level emulation: SIF and RPC servers (docs/iop-hle.md). PS2-specific; game-specific
# services, if ever needed, belong in game/, not here.
add_library(p3fes_iop STATIC src/sif.cpp src/servers.cpp src/virtual_disc.cpp src/pad.cpp src/disc_sectors.cpp src/cdvd_disc.cpp)
target_include_directories(p3fes_iop PUBLIC include PRIVATE src)
target_link_libraries(p3fes_iop PUBLIC p3fes_ee_kernel p3fes_dmac p3fes_guest_memory PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_iop_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_iop.cpp)
    target_include_directories(p3fes_iop_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_iop_tests PRIVATE p3fes_iop p3fes_warnings)
    add_test(NAME compatibility.iop COMMAND p3fes_iop_tests)
endif()
