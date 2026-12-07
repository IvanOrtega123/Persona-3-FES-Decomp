# Native stand-ins for CRI's IOP middleware (CRI_ADXI.IRX) at its RPC and transfer boundary
# (docs/cri-adx-replacement.md). No game addresses here.
add_library(p3fes_cri STATIC src/dtx.cpp src/sjrmt.cpp src/ps2rna.cpp src/stream_joint.cpp src/sjx.cpp)
target_include_directories(p3fes_cri PUBLIC include PRIVATE src)
target_link_libraries(p3fes_cri PUBLIC p3fes_iop p3fes_sound PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_cri_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_dtx.cpp tests/test_stream_joint.cpp)
    target_include_directories(p3fes_cri_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_cri_tests PRIVATE p3fes_cri p3fes_warnings)
    add_test(NAME compatibility.cri COMMAND p3fes_cri_tests)
endif()
