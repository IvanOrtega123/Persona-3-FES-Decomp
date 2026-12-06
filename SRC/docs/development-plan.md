# Prioritized development task list

Covers AGENTS.md section 17, item 9. Ordered by priority. Each task names its acceptance check.
Status: [x] done, [~] in progress, [ ] not started.

## Phase 0: research and initialization

- [x] **P0-1 Reference region.** Owner decision (2026-12-06): target the European release
      SLES-55354 first. AGENTS.md section 3.1 updated (original kept as `AGENTS.original.MD`).
- [x] P0-1b USA->EUR function map (`p3fes-funcmap`, `docs/eur-function-map.md`): 12,370 of 12,873
      reference functions placed with graded evidence; `config/symbol_addrs_sles55354.txt`.
- [~] P0-1c Placement by our own function discovery: done (832 more placed, mapped addresses
      confirmed as discovered starts for 99.8 % of `span_match`). Still open: instruction-level
      verification (needs a USA ELF, or compiling matched reference sources) and the 503 functions
      left in ambiguous stretches.
- [x] P0-2 Repository skeleton, CMake + presets, warnings-as-errors, build script.
- [x] P0-3 Repository status report, dependency plan, extraction design, format inventory, ELF
      known/unknowns, JIT plan (`docs/`).
- [~] P0-4 Git repository at the project root with game data ignored (done 2026-12-06, local only, no
      remote). License: open source, MIT (owner asked for open source, 2026-12-06).
- [ ] P0-5 CI: build + unit tests on a Windows runner (no game data needed).
- [ ] P0-6 Fill the remaining required docs from AGENTS.md section 15 as each subsystem starts.

## Phase 1: extraction tools

- [x] P1-1 ISO 9660 reader, CVM reader, SYSTEM.CNF parser, `p3fes-extract` with manifests and
      SHA-256 provenance; unit tests and optional real-disc test.
- [x] P1-2 ELF analyzer (`p3fes-elf info`): `executable/metadata/elf.json` with headers, sections,
      `.reginfo`, `.comment`, SHA-256; synthetic-ELF tests. (Segment dumps still to do.)
- [ ] P1-3 Inner container parser (PAC/BIN/CPK/PAK name/size/data series) with whole-disc check.
- [ ] P1-4 AFS archive parser and extractor.
- [ ] P1-5 TMX texture parser (+ PNG converter for viewing; raw kept).
- [ ] P1-6 BMD message parser; BF (FLW0) section reader.
- [ ] P1-7 TBL tables (battle data) layout research.
- [ ] P1-8 ADX header parser (+ WAV decode for verification), SE/HD/BD/SQ bank reader.
- [ ] P1-9 IRX/IOPRP inventory: which modules exist, versions, which are loaded.
- [ ] P1-10 Phase 1 acceptance: complete inventory reproducible from the image (manifest diff
      between two runs is empty).

## Phase 2: R5900 decoder and interpreter

- [x] P2-1 `docs/mips-r5900.md`: instruction set tables (MIPS III subset, R5900 additions, MMI,
      COP0/1, COP2 transfers and VU0 macro mode) with conventions and sources. Semantics notes are
      added with the interpreter (P2-4).
- [x] P2-2 Table-driven decoder (`compiler/mips-decoder`, 351 operations), one test vector per
      operation, undefined/non-canonical encodings, sweep test; `p3fes-disasm`.
- [ ] P2-3 `EEState`, `GuestMemory` (RDRAM, scratchpad, mirrors, MMIO hook interface).
  - GuestMemory half done 2026-12-06: `runtime/memory` (`p3fes_guest_memory`, `p3fes_guest_elf_loader`), docs/guest-memory.md.
- [x] P2-4 Reference interpreter (`runtime/interpreter`, `docs/interpreter.md`): integer,
      branches/delay slots, loads/stores, HI/LO, MMI, COP0, FPU and VU0 macro mode with PS2 float
      rules; all 351 operations executed by tests. Still open: hardware measurements listed in
      docs/interpreter.md, VU0 micro mode and CPCOND0 (Phase 4), larger golden programs.
- [~] P2-5 Conservative function discovery (`compiler/function-analysis`, `p3fes-funcscan`,
      `docs/function-discovery.md`): 14,618 functions with start evidence, 546 switch tables,
      `executable/metadata/functions.json`. Still open: Ghidra cross-check, the 5 uncovered
      stretches, a basic-block/CFG format for the JIT.

## Phase 3: first dynamic JIT

- [ ] P3-1 LLVM pinned to 23.1.7 (decided 2026-12-06); fetch/verify it, `LLJIT` smoke test behind
      `P3FES_ENABLE_JIT`.
- [ ] P3-2 to P3-7 as listed in `docs/jit-design.md` section 8.

## Continuation

The detailed plan for the next phases (ELF split, boot harness, kernel/IOP HLE, DMA/GS, VU, JIT,
verification) is `docs/continuation-plan.md`.

## Later phases

Phase 4 (EE services, DMA/GIF/VIF, VU interpreters, IOP HLE), Phase 5 (launcher, D3D11 renderer,
audio, input, saves), Phase 6 (game compatibility checkpoints from AGENTS.md 12.4), Phase 7 (mod
SDK), Phase 8 (other platforms) follow AGENTS.md section 13 and are planned in detail when Phase 3
nears completion.
