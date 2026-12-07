add_executable(p3fes_extraction_tests
    support/iso_builder.cpp
    extraction/test_main.cpp
    extraction/test_common.cpp
    extraction/test_iso9660.cpp
    extraction/test_extractor.cpp)
target_link_libraries(p3fes_extraction_tests PRIVATE p3fes_disc p3fes_iop p3fes_warnings)
add_test(NAME extraction.unit COMMAND p3fes_extraction_tests)

# Reads the developer's own disc image when P3FES_ISO is set; skipped otherwise.
add_executable(p3fes_real_disc_test extraction/test_real_disc.cpp)
target_link_libraries(p3fes_real_disc_test PRIVATE p3fes_disc p3fes_warnings)
add_test(NAME extraction.real_disc COMMAND p3fes_real_disc_test)
set_tests_properties(extraction.real_disc PROPERTIES SKIP_RETURN_CODE 77)

add_executable(p3fes_analysis_tests
    extraction/test_main.cpp
    analysis/test_elf32.cpp
    analysis/test_function_map.cpp)
target_link_libraries(p3fes_analysis_tests PRIVATE p3fes_elf p3fes_funcmap p3fes_warnings)
add_test(NAME analysis.unit COMMAND p3fes_analysis_tests)

add_executable(p3fes_compiler_tests
    extraction/test_main.cpp
    compiler/test_r5900_decoder.cpp
    compiler/test_function_discovery.cpp
    compiler/test_syscall_census.cpp
    compiler/test_segments.cpp)
target_link_libraries(p3fes_compiler_tests PRIVATE p3fes_funcanalysis p3fes_mips p3fes_warnings)
add_test(NAME compiler.unit COMMAND p3fes_compiler_tests)
