# Reference interpreter for the EE core (docs/interpreter.md). Depends on the decoder, the guest CPU
# state and guest memory; nothing game-specific, no platform code, no LLVM.
add_library(p3fes_interpreter STATIC
    src/ps2_float.cpp
    src/interpreter.cpp
    src/fast_interpreter.cpp
    src/vu0_macro.cpp)
target_include_directories(p3fes_interpreter PUBLIC include PRIVATE src)
target_link_libraries(p3fes_interpreter
    PUBLIC p3fes_ee_state p3fes_guest_memory p3fes_mips
    PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_interpreter_tests
        tests/test_main.cpp
        tests/test_ps2_float.cpp
        tests/test_integer.cpp
        tests/test_memory_cop0.cpp
        tests/test_mmi.cpp
        tests/test_fpu.cpp
        tests/test_vu0.cpp
        tests/test_fast.cpp)
    target_include_directories(p3fes_interpreter_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests tests)
    target_link_libraries(p3fes_interpreter_tests PRIVATE p3fes_interpreter p3fes_warnings)
    add_test(NAME runtime.interpreter COMMAND p3fes_interpreter_tests)
endif()
