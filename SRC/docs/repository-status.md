# Repository status report

Date: 2026-12-06. Covers AGENTS.md section 17, item 1.

## What existed before this work

| Location | Contents |
| --- | --- |
| `E:\Decomps\Ports\PS2\P3FES\AGENTS.MD` | Project charter (the source of every rule in this repository). |
| `E:\Decomps\Ports\PS2\P3FES\GAME\Persona 3 FES (Europe).iso` | The developer's own disc image, 4,596,236,288 bytes. Never modified and never committed. |
| `E:\Decomps\Ports\PS2\P3FES\SRC\` | Empty. |

There was no source code, no build system, no git repository and no documentation.

## Important finding: the local disc is the European release

AGENTS.md section 3.1 originally named **USA NTSC-U** as the initial development target; on 2026-12-06 the
owner changed it to Europe (backup of the original charter: `../AGENTS.original.MD`). The only disc image
available locally is the **European PAL** release:

| Field | Value (observed) |
| --- | --- |
| SYSTEM.CNF | `BOOT2=cdrom0:\SLES_553.54;1`, `VER=1.00`, `VMODE=PAL` |
| Serial | SLES-55354 |
| Boot ELF | `SLES_553.54`, 9,105,948 bytes |
| Volume | system id `PLAYSTATION`, 2,244,256 blocks of 2048 bytes, created 2008-07-17 |

Consequences:

* Everything built so far is region-neutral: the extractor identifies the region from the boot serial
  and records it in `manifest/game.json`.
* Community research (both reference projects below) targets **SLUS-21621 (USA)** and checks for
  that exact executable. Their addresses, symbol maps and function counts do **not** apply to the
  European ELF without being re-derived. Format knowledge (CVM, TMX, BMD, RMD...) is much more
  likely to carry over, but each claim must be re-checked on this disc.
* **Decision (project owner, 2026-12-06): the European release SLES-55354 is the primary target.**
  USA-based research is used as a reference, with addresses re-derived for the European ELF
  (`docs/development-plan.md`, P0-1 and P0-1b).
* Additional reference: [Megami-Decomps/p3fes-decomp](https://github.com/Megami-Decomps/p3fes-decomp)
  (CC0), a matching decompilation of USA SLUS_216.21. It reports Atlus code built with Metrowerks
  mwccps2 3.0.1 b210, RenderWare Graphics 3.7, CRI ADX/Sofdec built with ee-gcc 2.96, and Sony SDK
  3.0.2. These are USA-build facts; the European ELF's `.comment` reads
  `MW MIPS C Compiler (2.4.1.01)`, so the toolchain match must be verified, not assumed.

## What exists now

```
SRC/
  CMakeLists.txt, CMakePresets.json, .gitignore, .editorconfig, .clang-format, .clang-tidy
  README.md
  scripts/build.ps1             loads the VS developer environment, configures, builds, tests
  tools/common/                 bounded byte sources, SHA-256, JSON writer
  tools/iso-extractor/          ISO 9660 + CVM readers, SYSTEM.CNF parser, extractor, p3fes-extract CLI
  tests/                        unit tests with synthetic images + optional real-disc check
  docs/                         this report and the Phase 0/1 plans
```

The rest of the AGENTS.md layout (`compiler/`, `runtime/`, `compatibility/`, `engine/`, `game/`,
`modding/`, `platform/`) is intentionally not created yet: empty folders would suggest work that has
not been done.

## Build environment found on the machine

| Tool | Status |
| --- | --- |
| Visual Studio | 2026 Community (version 18), MSVC toolset 14.51 |
| CMake, Ninja | Bundled with Visual Studio (not on PATH; `scripts/build.ps1` loads them) |
| clang-cl | Not installed with Visual Studio |
| LLVM (for ORC JIT) | Not installed |
| Python | 3.15 (used only for ad-hoc inspection, not by the build) |
| Git | Installed. `SRC` is not yet a git repository |
| Ghidra | 12.2 at `E:\Decomps\tools\ghidra` (with the REA MCP bridge) |

## Existing community research reviewed

| Project | State observed 2026-12-06 | Use for this project |
| --- | --- | --- |
| [C-GBL/P3FES-Decompilation](https://github.com/C-GBL/P3FES-Decompilation) | Active. Static recompilation of SLUS-21621 into C++ (README: 14,500 functions), D3D11 renderer, AOT VU1. Refuses other regions by SHA-256. | Research reference only. Its architecture is static recompilation, which AGENTS.md rules out for this project. |
| [Virtual-AK/fes-pc-recomp](https://github.com/Virtual-AK/fes-pc-recomp) ("ps2-native-tools") | Active, MIT licensed. Python tools and format docs for SLUS-21621; browser and Windows builds. | Most useful format documentation (`docs/formats.md`). Its CVM finding (plain ISO 9660 at 0x1800, not encrypted) matches what this disc shows. |
| [ShrineFox P3FES modding docs](https://docs.shrinefox.com/getting-started/persona-3-fes-ps2-mod-support) | Community modding guide (USA disc). | Mod-loader conventions to keep compatible with later (Phase 7). |

Neither project is a dynamic recompiler; nothing in them is copied here.
