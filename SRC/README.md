# P3FES Native

A standalone, moddable native reconstruction of Persona 3 FES (PlayStation 2) built around **dynamic
recompilation** of the original MIPS R5900 code with LLVM ORC. The project rules are in
[`../AGENTS.MD`](../AGENTS.MD).

**Status: Phase 1/2.** Disc extraction, ELF metadata, an R5900 decoder and disassembler, function
discovery for the European executable and a USA→Europe function map exist. Nothing runs game code yet:
there is no interpreter or JIT. Target release: **Persona 3 FES Europe, SLES-55354**.

This repository contains no game data. You need your own legally obtained disc image.

## Quick start

```powershell
./scripts/build.ps1 -Preset windows-msvc-release
./build/windows-msvc-release/tools/p3fes-extract.exe inspect  "D:\path\to\disc.iso"
./build/windows-msvc-release/tools/p3fes-extract.exe extract  "D:\path\to\disc.iso" "D:\P3FES-Extracted" --hash-image

# Executable analysis (only reads the extracted ELF)
./build/windows-msvc-release/tools/p3fes-elf.exe      info "D:\P3FES-Extracted\executable\main.elf"
./build/windows-msvc-release/tools/p3fes-funcscan.exe "D:\P3FES-Extracted\executable\main.elf" functions.json
./build/windows-msvc-release/tools/p3fes-disasm.exe   "D:\P3FES-Extracted\executable\main.elf" 100008 +32 --symbols config\symbol_addrs_sles55354.txt
```

## Documentation

| Document | Contents |
| --- | --- |
| [docs/repository-status.md](docs/repository-status.md) | What exists, the region finding, tools on the machine, reference projects |
| [docs/build-instructions.md](docs/build-instructions.md) | Build steps, CMake layout, Windows dependency plan |
| [docs/extraction-pipeline.md](docs/extraction-pipeline.md) | Extraction stages, output package, safety rules |
| [docs/asset-formats.md](docs/asset-formats.md) | Format inventory of the disc |
| [docs/executable-analysis.md](docs/executable-analysis.md) | Known and unknown ELF characteristics |
| [docs/eur-function-map.md](docs/eur-function-map.md) | USA→Europe function map: method, results, limits |
| [docs/mips-r5900.md](docs/mips-r5900.md) | R5900 decoder: instruction tables, conventions, cross-checks |
| [docs/function-discovery.md](docs/function-discovery.md) | Functions of the European executable: method, results, limits |
| [docs/jit-design.md](docs/jit-design.md) | R5900 dynamic recompiler plan |
| [docs/testing.md](docs/testing.md) | Test suite and next tests |
| [docs/development-plan.md](docs/development-plan.md) | Prioritized task list |
| [docs/continuation-plan.md](docs/continuation-plan.md) | Next phases: ELF split, boot harness, kernel/IOP HLE, GS/VU, JIT, verification |
| [docs/reverse-engineering-notes.md](docs/reverse-engineering-notes.md) | Facts, observations, hypotheses, unknowns |
