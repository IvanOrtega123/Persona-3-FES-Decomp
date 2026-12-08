# Offline tools (Phase 1). These never run inside the game runtime.

# --- p3fes_tools_common: byte sources, SHA-256, JSON writer ---
add_library(p3fes_tools_common STATIC
    common/src/byte_source.cpp
    common/src/sha256.cpp
    common/src/json_writer.cpp
    common/src/symbol_file.cpp)
target_include_directories(p3fes_tools_common PUBLIC common/include)
target_link_libraries(p3fes_tools_common PRIVATE p3fes_warnings)

# --- p3fes_disc: ISO 9660, CVM, SYSTEM.CNF, extraction pipeline ---
add_library(p3fes_disc STATIC
    iso-extractor/src/iso9660.cpp
    iso-extractor/src/cvm.cpp
    iso-extractor/src/system_cnf.cpp
    iso-extractor/src/extractor.cpp
    iso-extractor/src/sector_map.cpp)
target_include_directories(p3fes_disc PUBLIC iso-extractor/include)
target_link_libraries(p3fes_disc PUBLIC p3fes_tools_common PRIVATE p3fes_warnings)

# --- p3fes-extract command-line tool ---
add_executable(p3fes-extract iso-extractor/src/main.cpp)
target_link_libraries(p3fes-extract PRIVATE p3fes_disc p3fes_warnings)

# --- p3fes_elf: ELF32 parser + p3fes-elf tool ---
add_library(p3fes_elf STATIC elf-analyzer/src/elf32.cpp)
target_include_directories(p3fes_elf PUBLIC elf-analyzer/include)
target_link_libraries(p3fes_elf PUBLIC p3fes_tools_common PRIVATE p3fes_warnings)

add_executable(p3fes-elf elf-analyzer/src/main.cpp)
target_link_libraries(p3fes-elf PRIVATE p3fes_elf p3fes_warnings)

# --- p3fes_funcmap: reference-build -> target-build function mapping ---
add_library(p3fes_funcmap STATIC function-mapper/src/function_map.cpp)
target_include_directories(p3fes_funcmap PUBLIC function-mapper/include)
target_link_libraries(p3fes_funcmap PUBLIC p3fes_tools_common PRIVATE p3fes_warnings)

add_executable(p3fes-funcmap function-mapper/src/main.cpp)
target_link_libraries(p3fes-funcmap PRIVATE p3fes_funcmap p3fes_funcanalysis p3fes_elf p3fes_warnings)

# --- p3fes-disasm / p3fes-funcscan: R5900 disassembly and function discovery of an ELF ---
add_executable(p3fes-disasm disassembler/src/main.cpp)
target_link_libraries(p3fes-disasm PRIVATE p3fes_mips p3fes_elf p3fes_warnings)

add_executable(p3fes-funcscan function-scanner/src/main.cpp)
target_link_libraries(p3fes-funcscan PRIVATE p3fes_funcanalysis p3fes_mips p3fes_elf p3fes_warnings)

# --- p3fes-syscalls: EE kernel call census (docs/kernel-hle.md) ---
add_executable(p3fes-syscalls syscall-census/src/main.cpp)
target_link_libraries(p3fes-syscalls PRIVATE p3fes_funcanalysis p3fes_mips p3fes_elf p3fes_ee_kernel p3fes_warnings)

# --- p3fes-segments: code/data classification of the image (docs/executable-analysis.md) ---
add_executable(p3fes-segments segments/src/main.cpp)
target_link_libraries(p3fes-segments PRIVATE p3fes_funcanalysis p3fes_mips p3fes_elf p3fes_tools_common p3fes_warnings)

# --- p3fes-run: boot harness, original code on the reference interpreter + kernel HLE (docs/boot-harness.md) ---
add_executable(p3fes-run boot-harness/src/main.cpp)
target_link_libraries(p3fes-run PRIVATE p3fes_render p3fes_input p3fes_sound p3fes_interpreter p3fes_vu p3fes_iop p3fes_cri p3fes_gs p3fes_game_sles55354 p3fes_ee_kernel p3fes_guest_elf_loader p3fes_tools_common p3fes_warnings)

if(WIN32)
    target_link_libraries(p3fes-run PRIVATE p3fes_platform_audio p3fes_platform_graphics p3fes_platform_input)
endif()

# --- p3fes-sfd: native decode of an SFD movie's video, frames to PNG (docs/video-playback.md) ---
add_executable(p3fes-sfd sfd-decoder/src/main.cpp)
target_link_libraries(p3fes-sfd PRIVATE p3fes_video p3fes_sound p3fes_warnings)
