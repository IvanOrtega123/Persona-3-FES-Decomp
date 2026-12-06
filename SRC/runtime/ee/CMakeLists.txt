# Guest EE core state (docs/ee-state.md). Header-first: other runtime modules (interpreter, JIT)
# include p3fes/ee/ee_state.hpp. No dependency on the decoder, memory, platform or game code.
add_library(p3fes_ee_state STATIC src/ee_state.cpp)
target_include_directories(p3fes_ee_state PUBLIC include)
target_compile_features(p3fes_ee_state PUBLIC cxx_std_20)
target_link_libraries(p3fes_ee_state PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    add_executable(p3fes_ee_state_tests
        ${PROJECT_SOURCE_DIR}/tests/extraction/test_main.cpp
        tests/test_ee_state.cpp)
    target_include_directories(p3fes_ee_state_tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_link_libraries(p3fes_ee_state_tests PRIVATE p3fes_ee_state p3fes_warnings)
    add_test(NAME runtime.ee_state COMMAND p3fes_ee_state_tests)
endif()
