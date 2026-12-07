# EE kernel high-level emulation (docs/kernel-hle.md). PS2-specific, not game-specific, no platform code.
add_library(p3fes_ee_kernel STATIC src/syscall_names.cpp src/intc.cpp src/timers.cpp src/kernel.cpp)
target_include_directories(p3fes_ee_kernel PUBLIC include PRIVATE src)
target_link_libraries(p3fes_ee_kernel PUBLIC p3fes_ee_state p3fes_guest_memory p3fes_dmac PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_kernel_tests ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp tests/test_syscall_names.cpp tests/test_timers.cpp tests/test_threads.cpp)
    target_include_directories(p3fes_kernel_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_kernel_tests PRIVATE p3fes_ee_kernel p3fes_warnings)
    add_test(NAME compatibility.kernel COMMAND p3fes_kernel_tests)
endif()
