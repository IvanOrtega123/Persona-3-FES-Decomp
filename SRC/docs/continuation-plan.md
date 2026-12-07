# Continuation plan: from "tools + interpreter" to running original code

Date: 2026-12-06. Builds on `development-plan.md` (task list), `jit-design.md`, `eur-function-map.md`,
`executable-analysis.md`, `guest-memory.md`, `interpreter.md` and `reverse-engineering-notes.md`.
Tags follow `reverse-engineering-notes.md`: **Fact**, **Observed**, **Hypothesis**, **Unknown**,
**Decision**.

## 1. Where the project stands

| Area | State | Source |
| --- | --- | --- |
| Disc + CVM extraction, manifests, SHA-256 | Done, tested | `extraction-pipeline.md` |
| ELF metadata (`p3fes-elf`) | Done; segment dumps to do | `executable-analysis.md` |
| R5900 decoder (351 ops), disassembler | Done, tested | `mips-r5900.md` |
| Function discovery (14,618 EUR functions, 546 switch tables) | Done; CFG format for JIT to do | `function-discovery.md` |
| USA→EUR function map (12,370 / 12,873 placed) | Done; byte-level verification open | `eur-function-map.md` |
| `EEState`, `GuestMemory`, ELF loader | Done, tested | `ee-state.md`, `guest-memory.md` |
| Reference interpreter (all 351 ops, PS2 float rules, VU0 macro) | Done, tested | `interpreter.md` |
| Git | Repository at the project root, game data ignored (2026-12-06) | `../../.gitignore` |
| Kernel/BIOS HLE, IOP/SIF, DMA/GIF/VIF/GS, VU micro mode, JIT, renderer | **Not started** | — |

Nothing executes game code end to end yet.

## 2. Path decision: matching decomp vs. static recomp vs. this project's JIT

* **Static recompilation** (the C-GBL and fes-pc-recomp approach) is ruled out by AGENTS.md §2. It
  stays a research reference only.
* **Matching decompilation** of the EUR ELF (C that rebuilds byte-identical with the original
  Metrowerks compiler) is **not** the execution path: AGENTS.md wants the original MIPS code run
  through the JIT. Its value here is *knowledge*: names, structure layouts, call semantics.
* **Decision (proposed, owner may override):** do not start a matching-decomp track for EUR.
  Instead keep an **annotated** decomp: import the USA decomp's names, types and struct layouts from
  Megami-Decomps/p3fes-decomp (CC0) through the function map, and use them to (a) choose HLE
  boundaries, (b) read the game's logic, (c) build later modding hooks. The executed code stays the
  original EUR bytes.
* Where a matched USA C function exists, it can still serve as a **verification oracle** (section 4.2).

## 3. Workstreams, in priority order

Each item lists its deliverable and an acceptance check. IDs continue `development-plan.md`.

### W1. Split the EUR ELF into code / rodata / data / BSS (P1-2b, P0-1c)

The `main` section mixes code and data; the JIT, the HLE layer and data-symbol mapping all need
reliable boundaries.

1. Confirm the BSS hypothesis (0x007D0200-0x009AF000) by finding the crt0 clear loop from the entry
   point 0x00100008 and the `_gp`/stack setup. Acceptance: the interpreter, run from the entry point
   with a stub kernel, clears exactly that range (trace check).
2. **Done (heuristic data kinds, see executable-analysis.md "Segments"):** classify regions above the last call-reached code (0x005A33A4): switch tables (already known),
   float constants, strings, pointer tables, embedded VU microcode, CRI/RenderWare/SDK library data.
   Output `config/sles55354.segments.json` (address ranges + kind + evidence grade), validated by a
   test that every discovered function lies in a `code` range and no switch table lies in one.
3. List EUR-only functions (discovered starts with no USA counterpart) and the PAL-inserted regions
   (where the delta grows). These are the places region behaviour differs.
4. Map **data** symbols: anchor USA data addresses via `lui/addiu` and `gp`-relative references from
   already-mapped functions in both builds (same instruction position in the same function → paired
   data address). Output a data delta table like `usa_to_eur_delta_runs.json`. Unknown today why the
   data layout differs (`eur-function-map.md`).
5. Settle the 503 unmapped USA functions where possible with the byte-level method in §4.2.

### W2. Boot harness: run original code under the interpreter (new, P4-0)

A small runner `p3fes-run` (tool, not the final launcher) that loads `main.elf` into `GuestMemory`,
sets up the EE state the kernel would, and runs the reference interpreter with:

* a syscall dispatcher (W3) that logs every unknown syscall and stops;
* the existing `LoggingMmioStub` recording every MMIO address touched;
* an instruction/branch trace ring buffer and a "stop at PC" option;
* function names from `config/symbol_addrs_sles55354.txt` in logs.

This is the main *discovery instrument*: it answers the open items "which syscalls", "which MMIO
ranges", "which IRX are loaded" from evidence rather than guesses. Acceptance: deterministic run log
from the entry point until the first unimplemented service, reproducible run to run.

The JIT (W7) does not block W2–W6; the interpreter is fast enough for boot-path research.

### W3. EE kernel / BIOS HLE (`compatibility/kernel`)

The game calls the EE kernel through `syscall` with the number in `$v1` via the Sony SDK `libkernel`
wrappers (**Fact** for PS2 SDK titles in general; the exact set used by P3FES is **Unknown**).

1. Static census: scan the ELF for `syscall` sites and the `$v1` constant loaded before each; produce
   `executable/metadata/syscalls.json` (number, sites, enclosing function name). Cross-check against
   the numbers ps2tek and PCSX2 document. Acceptance: every site classified or listed as unresolved.
2. Implement in order of first use in W2: memory/stack setup (`SetupThread`, `SetupHeap`,
   `EndOfHeap`), `FlushCache`, `GsPutIMR`/`SetGsCrt`, interrupt and DMAC handlers
   (`AddIntcHandler`, `AddDmacHandler`, `EnableIntc`...), threads (`CreateThread`, `StartThread`,
   priorities, `RotateThreadReadyQueue`, `SleepThread`/`WakeupThread`), semaphores and event flags,
   alarms, `SifSetDma`/`SifDmaStat` (feeds W4).
3. A deterministic **EE thread scheduler**: kernel threads are cooperative with priority preemption
   on kernel calls and interrupts. Each guest thread owns an `EEState` copy; switching is a state swap
   in the runtime, never a host thread per guest thread (keeps runs reproducible).
4. Interrupt delivery: VBLANK start/end, timers, DMAC completion, driven by a scheduler clock in
   `runtime/scheduler`. Exact timing **Unknown**; start with frame-based VBLANK and measure.

Every syscall gets a unit test against documented behaviour. Unimplemented calls stop with a clear
log entry; none silently return success (AGENTS.md §2).

### W4. IOP / SIF HLE (`compatibility/iop`)

**Observed:** the ELF loads 16 IRX modules from `cdrom0:\LIB31\`; roles of `IRX_NEW` and `FTP_IRX`
are **Unknown**. AGENTS.md §7.5 asks for high-level replacement, not IOP emulation.

**Decision (proposed):** HLE at the **SIF RPC boundary** on the EE side: intercept `sceSifCallRpc`
(and bind/init) and serve each RPC server ID with a native implementation. Fallback, per service,
is HLE at the EE library function (e.g. `sceCdRead`, `scePadRead`) via the function map, when the RPC
protocol is not documented enough. No R3000 IOP CPU is emulated unless a service proves impossible
otherwise; that would be recorded as a decision.

**Decided 2026-12-07 (owner):** for services behind Sony-only drivers (memory card through
DBCMAN/MC2_S1, sound), replace the **EE libraries** linked into the game at their entry points
(`compatibility/hle`, docs/function-replacement.md), not the IRX modules. Done for libmc2
(docs/libmc2-replacement.md); libsdr and the Standard Kit settings are replaced too
(docs/sound-replacement.md); the CRI ADX IOP half is being replaced (docs/cri-adx-replacement.md): DTX, stream joints, SJX, SJRMT and PS2RNA settings are done; PS2RNA playback (PCM consumption, audio output) waits until the game starts a player. Next: sector-level disc reads for the CRI file system (DATA.CVM).

Services, in expected boot order:

1. Module loading (`sceSifLoadModule`): record which IRX are requested. **Changed (done):** loads
   succeed for every module present on the disc and the run stops at the first bind to a server
   with no HLE, because a failed load makes the game retry forever (docs/iop-hle.md §3).
2. **CD/DVD** (`cdvdfsv`): the game reads files and raw sectors. **Hypothesis:** CRI CVFS/ROFS
   (strings `CVFS 2.39`, `ROFS 1.77`) read CVM archives by sector. Since the runtime must not use the
   ISO, the HLE serves sector reads from a **virtual disc** built from the extracted files plus the
   preserved ISO 9660 directory metadata (sector → file + offset table generated at extraction).
   Acceptance: every sector read during boot resolves to an extracted file; checksum tests against
   the manifest.
3. **Pad** (`padman`/`sio2man`): DualShock 2 report from the platform input layer.
4. **Memory card** (`mcman`/`mcserv`): folder-backed card, format documented before use.
5. **Sound** (libsd/SDR + CRI ADX streaming, SE banks): native SPU2 compatibility layer in
   `compatibility/audio`; initially a logged no-audio implementation clearly marked as placeholder.

### W5. DMA, GIF, VIF and GS (`compatibility/dma`, `compatibility/graphics`)

1. DMAC register model and channel semantics (chain/normal/interleave modes) for the channels the
   game uses (W2 log tells which). Preserve ordering; completion raises interrupts through W3.
2. GIF: PATH1/2/3 arbitration, GIFtag parsing (PACKED/REGLIST/IMAGE) into a typed command stream.
3. GS privileged registers (PMODE, DISPFB, DISPLAY, CSR; started: `compatibility/graphics`
   `GsPrivileged`, docs/graphics-compatibility.md) and the GS local-memory model (swizzled
   PSMCT32/16/8/4 layouts, CLUT) as a **software reference** first.
4. Acceptance: GS command streams captured from PCSX2 (GS dumps of the developer's own runs) render
   to the same framebuffer in the software reference. The D3D11 renderer (Phase 5) consumes the
   normalized stream later and is tested against the software reference.

### W6. VU0 micro mode and VU1 (`runtime/vu0`, `runtime/vu1`)

**Observed:** RenderWare Graphics 3.7 (USA build report) is linked; RW's PS2 pipelines upload VU1
microcode via VIF `MPG` and draw through VU1 → GIF PATH1. So 3D needs VU1; **Unknown** whether the
logo/title screens do.

1. Find embedded microprograms (VIF `MPG` packets in data, W1) and list them with sizes.
2. VU interpreter sharing the VU0 macro semantics already in `runtime/interpreter` (same float rules),
   with upper/lower pairs, the pipeline-visible behaviours that matter (Q/P latency, flag delays)
   documented case by case.
3. VIF1 unpack modes and the VU1 → GIF path.
4. Acceptance: each extracted microprogram runs on recorded input packets and matches captured
   output (PCSX2 reference).

### W7. JIT (Phase 3, unchanged scope)

Follow `jit-design.md` §8: pin LLVM, `LLJIT` smoke test, straight-line ALU, branches/delay slots,
loads/stores, HI/LO, exceptions, controlled test ELF identical under interpreter and JIT. Then wire
the JIT into `p3fes-run` behind a switch, with the **lockstep** mode (each block run both ways) on the
real boot path as the strongest differential test available.

LLVM is pinned to 23.1.7 (owner decision 2026-12-06, `build-instructions.md`).

## 4. Verification strategy

### 4.1 Against the original game (authorized reference environment)

* PCSX2 running the developer's own disc as the behaviour reference (AGENTS.md §12.4). Not a runtime
  dependency.
* Function-boundary traces: log (PC, `$a0-$a3`, `$v0`) on entry/exit of named functions in both
  PCSX2 (via its debugger or a trace build) and `p3fes-run`; compare the first divergence.
* Checkpoint states from AGENTS.md §12.4 (startup, Atlus logo, title, main menu...) as screenshots +
  structured logs.

### 4.2 Against the USA decomp

* **Byte-level function verification:** compile each *matched* C function of Megami-Decomps with the
  same compiler configuration that project uses, mask relocations, and compare with the EUR bytes at
  the mapped address. New grade `bytes_match` in `function_map.json`. This upgrades the current
  structural evidence and resolves part of the 503 unmapped functions. **Depends** on the developer
  legally having that toolchain; if not, the check stays structural and is documented as such.
* Struct and global layouts imported from the USA decomp are tagged **Hypothesis** until a EUR access
  pattern confirms them (same field offsets in the mapped EUR function).

### 4.3 Inside the project

* Interpreter vs JIT differential tests (AGENTS.md §12.2), lockstep on real code (W7).
* Golden tests per HLE service; regression test per bug fix.

## 5. Milestones and acceptance

| # | Milestone | Acceptance |
| --- | --- | --- |
| M1 | ELF split + syscall census | `segments.json` and `syscalls.json` generated reproducibly, tests pass |
| M2 | Boot to first kernel wait | `p3fes-run` executes crt0 → `main` → first `SleepThread`/VBLANK wait with all syscalls on that path implemented; MMIO log recorded |
| M3 | IOP up | Module loads and the first CD reads served from extracted files; pad and memcard RPCs answered |
| M4 | First GS output | Atlus logo (or first image the game sends) rendered by the software GS reference, compared to PCSX2 |
| M5 | JIT on real code | Same boot path to M4 under JIT with lockstep reporting no divergence |
| M6 | Native window | D3D11 renderer + input + audio placeholder; title screen reachable without the ISO |

M2–M4 run on the interpreter; M5 is the first point where AGENTS.md's JIT claim applies to game code.

## 6. Immediate next tasks (suggested order)

1. W1.1 + W3.1: crt0/BSS confirmation and syscall census (small, unblock everything).
2. W2: `p3fes-run` skeleton with syscall dispatcher, MMIO log, trace, symbol names.
3. W3.2–3.3: syscalls on the boot path, thread scheduler.
4. W1.2: segment classification (needed before VU microcode search and data mapping).
5. W7 milestones 1–2 in parallel once LLVM is pinned.

## 7. Decisions needed from the owner

* ~~License~~ **Decided 2026-12-06: open source, MIT** (`LICENSE`).
* ~~LLVM version~~ **Decided 2026-12-06: latest stable, LLVM 23.1.7**, official prebuilt package
  first (`build-instructions.md`).
* Whether a USA executable or the Metrowerks toolchain is available for §4.2; otherwise verification
  stays structural.
* Confirm the proposed decision above: no matching-decomp track (§2). ~~IOP drivers~~ **Decided
  2026-12-07: replace the EE libraries natively** (W4, docs/function-replacement.md).
