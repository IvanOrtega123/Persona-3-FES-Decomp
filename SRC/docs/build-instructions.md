# Build instructions and Windows dependency plan

Covers AGENTS.md section 17, items 2 (dependency plan) and 3 (CMake configuration).

## Building today (Phase 1)

Requirements: Visual Studio 2022 or later with the "Desktop development with C++" workload. CMake and
Ninja come with it. Nothing else is needed for the extraction tools.

```powershell
./scripts/build.ps1                                # Debug build + unit tests
./scripts/build.ps1 -Preset windows-msvc-release   # optimized build (use this for real extraction)
```

From a "x64 Native Tools" developer prompt the plain commands also work:

```
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug
```

To include the read-only check against your own disc image, set `P3FES_ISO` first:

```powershell
$env:P3FES_ISO = "D:\path\to\your\disc.iso"
./scripts/build.ps1
```

## CMake layout

* `CMakeLists.txt` sets C++20, refuses in-source builds and defines `p3fes_warnings`
  (`/W4 /WX /permissive- /utf-8` on MSVC, `-Wall -Wextra -Wpedantic -Wconversion -Werror` elsewhere).
* Options: `P3FES_BUILD_TESTS` (ON), `P3FES_WARNINGS_AS_ERRORS` (ON), `P3FES_ENABLE_JIT` (OFF until
  Phase 3; when ON it requires `find_package(LLVM CONFIG)`).
* `tools/CMakeLists.txt`: `p3fes_tools_common` and `p3fes_disc` static libraries, `p3fes-extract` tool.
* `tests/CMakeLists.txt`: `extraction.unit` and `extraction.real_disc` (skipped with code 77 when
  `P3FES_ISO` is unset).
* `CMakePresets.json`: `windows-msvc-debug`, `windows-msvc-release`, and `windows-msvc-jit`
  (expects `P3FES_LLVM_ROOT` to point at a pinned LLVM install).

Each future layer (`compiler/`, `runtime/`, ...) gets its own `CMakeLists.txt` and static library with
explicit `target_link_libraries` edges so that forbidden dependencies (for example `compiler` ->
`game`) are impossible to express by accident.

## Dependency plan

Principle: no reliance on globally installed packages; every third-party version is pinned and
recorded in `THIRD_PARTY_NOTICES.md` when it is introduced.

| Dependency | Needed from | Plan | Pinning |
| --- | --- | --- | --- |
| MSVC toolset | now | Visual Studio 2022+ (found: VS 2026, MSVC 14.51) | Documented minimum; CI image later |
| CMake >= 3.25, Ninja | now | Bundled with Visual Studio | `cmakeMinimumRequired` in presets |
| LLVM with ORC (LLJIT) | Phase 3 | Prebuilt LLVM development package or a project build of LLVM (Release, `LLVM_TARGETS_TO_BUILD=X86;AArch64`, static libs, `/MD`), installed to a path given by `P3FES_LLVM_ROOT`. A build script under `scripts/` will produce it reproducibly. | **Decision (owner, 2026-12-06): latest stable release, LLVM 23.1.7** (tag `llvmorg-23.1.7`, published 2026-12-02; open source, Apache-2.0 with LLVM exception). Use the official `clang+llvm-23.1.7-x86_64-pc-windows-msvc.tar.xz` from the GitHub release, verified against its `.sig`; fall back to a local build of the same tag if the package lacks the static ORC libs or the CRT setting doesn't match. Later 23.1.x point releases may be adopted after the JIT tests pass; a move to 24.x is a separate decision. Verify the ORC API against the 23.1 docs before writing JIT code. |
| SDL3 | Phase 5 | CMake `FetchContent` at a release tag, or vcpkg manifest mode with a baseline | Tag / vcpkg baseline commit |
| Dear ImGui | Phase 4 (debug UI) | `FetchContent` at a release tag (docking branch optional) | Tag |
| Direct3D 11 | Phase 5 | Windows SDK (comes with Visual Studio); its `fxc.exe` compiles the HLSL shaders at build time | SDK version in presets |
| Vulkan SDK | later | Only when the Vulkan backend starts | SDK version |
| Lua | Phase 7 | Evaluate Lua 5.4 via `FetchContent` | Tag |
| Test framework | soon | The current tests use a tiny in-tree harness to avoid any download. Move to Catch2 v3 or doctest via `FetchContent` once network fetches are acceptable for the build. | Tag |
| Ghidra 12.2 | research | Installed at `E:\Decomps\tools\ghidra`; not a build dependency | n/a |

vcpkg (manifest mode) is the preferred route if more than two or three libraries accumulate, because
it gives one baseline commit for all of them.
