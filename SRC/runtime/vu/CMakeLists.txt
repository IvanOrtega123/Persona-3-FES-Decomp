# Vector units (docs/vu-architecture.md). For now: the control registers the EE writes with ctc2.
add_library(p3fes_vu STATIC src/vu_control.cpp)
target_include_directories(p3fes_vu PUBLIC include PRIVATE src)
target_link_libraries(p3fes_vu PUBLIC p3fes_ee_state PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_vu_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_vu_control.cpp)
    target_include_directories(p3fes_vu_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_vu_tests PRIVATE p3fes_vu p3fes_warnings)
    add_test(NAME runtime.vu COMMAND p3fes_vu_tests)
endif()
