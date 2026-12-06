# Guest EE memory (docs/guest-memory.md). No game-specific or platform code.
add_library(p3fes_guest_memory STATIC src/guest_memory.cpp)
target_include_directories(p3fes_guest_memory PUBLIC include)
target_link_libraries(p3fes_guest_memory PRIVATE p3fes_warnings)

# ELF -> guest memory loader. Separate target because it uses the ELF32 parser
# that currently lives in tools/elf-analyzer (see docs/guest-memory.md).
add_library(p3fes_guest_elf_loader STATIC src/elf_loader.cpp)
target_include_directories(p3fes_guest_elf_loader PUBLIC include)
target_link_libraries(p3fes_guest_elf_loader PUBLIC p3fes_guest_memory p3fes_elf PRIVATE p3fes_warnings)

if(P3FES_BUILD_TESTS)
    set(_t ${PROJECT_SOURCE_DIR}/tests)
    add_executable(p3fes_memory_tests ${_t}/extraction/test_main.cpp ${_t}/memory/test_guest_memory.cpp)
    target_link_libraries(p3fes_memory_tests PRIVATE p3fes_guest_elf_loader p3fes_warnings)
    add_test(NAME memory.unit COMMAND p3fes_memory_tests)

    # Loads the developer's own main.elf when P3FES_MAIN_ELF is set; skipped otherwise.
    add_executable(p3fes_memory_real_elf_test ${_t}/memory/test_real_elf.cpp)
    target_link_libraries(p3fes_memory_real_elf_test PRIVATE p3fes_guest_elf_loader p3fes_warnings)
    add_test(NAME memory.real_elf COMMAND p3fes_memory_real_elf_test)
    set_tests_properties(memory.real_elf PROPERTIES SKIP_RETURN_CODE 77)
endif()
