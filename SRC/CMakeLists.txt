cmake_minimum_required(VERSION 3.25)

project(P3FESNative
    VERSION 0.1.0
    DESCRIPTION "Persona 3 FES standalone native reconstruction (dynamic recompilation)"
    LANGUAGES CXX)

if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
    message(FATAL_ERROR "In-source builds are not allowed; use a preset (cmake --preset windows-msvc-debug).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(P3FES_BUILD_TESTS "Build unit tests" ON)
option(P3FES_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
# The JIT needs LLVM; it is not required until Phase 3 (docs/jit-design.md).
option(P3FES_ENABLE_JIT "Build components that depend on LLVM ORC" OFF)

# Shared warning settings for every first-party target.
add_library(p3fes_warnings INTERFACE)
if(MSVC)
    target_compile_options(p3fes_warnings INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
    if(P3FES_WARNINGS_AS_ERRORS)
        target_compile_options(p3fes_warnings INTERFACE /WX)
    endif()
    target_compile_definitions(p3fes_warnings INTERFACE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(p3fes_warnings INTERFACE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
    if(P3FES_WARNINGS_AS_ERRORS)
        target_compile_options(p3fes_warnings INTERFACE -Werror)
    endif()
endif()

if(P3FES_ENABLE_JIT)
    find_package(LLVM 23.1 CONFIG REQUIRED) # pinned 23.1.7, docs/build-instructions.md
    message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
endif()

add_subdirectory(compiler)
add_subdirectory(tools)

if(P3FES_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Guest EE core state (after enable_testing so its tests register).
add_subdirectory(runtime/ee)

# Guest EE memory: RDRAM, scratchpad, translation, MMIO, ELF loading (docs/guest-memory.md).
add_subdirectory(runtime/memory)

# Reference interpreter for the EE core: the oracle for the JIT (docs/interpreter.md).
add_subdirectory(runtime/interpreter)

# Vector units: control registers for now (docs/vu-architecture.md).
add_subdirectory(runtime/vu)

# EE kernel high-level emulation: syscall names, kernel services (docs/kernel-hle.md).
add_subdirectory(compatibility/dma)
add_subdirectory(compatibility/kernel)
add_subdirectory(compatibility/iop)

# Native replacement of guest functions, and the EE libraries replaced that way
# (docs/function-replacement.md, docs/libmc2-replacement.md).
add_subdirectory(compatibility/hle)
add_subdirectory(compatibility/libmc2)
add_subdirectory(compatibility/audio)
add_subdirectory(compatibility/libsdr)
add_subdirectory(compatibility/sk)
add_subdirectory(compatibility/cri)

# GS compatibility: privileged registers (docs/graphics-compatibility.md).
add_subdirectory(compatibility/graphics)

# Native movie decoding: SFD demultiplexing and MPEG video (docs/video-playback.md).
add_subdirectory(engine/video)
add_subdirectory(engine/audio)
add_subdirectory(engine/renderer)
add_subdirectory(engine/input)
if(WIN32)
    add_subdirectory(platform/windows/audio)
    add_subdirectory(platform/windows/graphics)
    add_subdirectory(platform/windows/input)
endif()
add_subdirectory(compatibility/sofdec)

# Game code rewritten as readable C++ (docs/native-game-code.md), then the executable-specific
# bindings (game layer).
add_subdirectory(game/decomp)
add_subdirectory(game/port)
add_subdirectory(game/sles55354)
