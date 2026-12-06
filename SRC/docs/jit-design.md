# MIPS R5900 dynamic recompiler: implementation plan

Covers AGENTS.md section 6 and section 17, item 7. This is a plan; no JIT code exists yet.

The architecture is **dynamic recompilation**: guest code is decoded and compiled to host code at run
time, on first execution, by LLVM ORC. A persistent cache may later store machine code that the JIT
produced at run time; it is never produced ahead of time by a separate build step, and it is
always revalidated against the guest bytes and compiler version before use.

## 1. Components and dependencies

```
compiler/mips-decoder            pure: 32-bit word -> DecodedInst (no state, no LLVM)
compiler/function-analysis       blocks, CFG, function discovery (uses decoder only)
compiler/intermediate-representation   small typed IR of guest semantics
compiler/jit-backend             IR -> LLVM IR -> ORC LLJIT; owns LLVM
runtime/ee                       EEState, interpreter, dispatcher, exceptions
runtime/memory                   GuestMemory (32 MiB RDRAM, scratchpad, mirrors, MMIO hooks)
runtime/code-cache               guest->host map, invalidation, persistent metadata
```

`compiler/*` must not depend on `game/*` or on any platform API; `jit-backend` is the only target that
links LLVM, and it is only built with `P3FES_ENABLE_JIT=ON`.

## 2. Guest state (runtime/ee)

```cpp
struct alignas(16) GuestGpr { std::uint64_t lo; std::uint64_t hi; };   // 128-bit R5900 GPR

struct EEState {
    GuestGpr gpr[32];          // r0 reads as zero; writes are discarded by codegen
    std::uint64_t hi, lo;      // HI/LO pipeline 0
    std::uint64_t hi1, lo1;    // HI1/LO1 pipeline 1 (MULT1/DIV1/MADD1...)
    std::uint32_t sa;          // shift amount register (QFSRV)
    std::uint32_t pc;
    std::uint32_t nextPc;      // used only by the interpreter for delay slots
    Cop0State cop0;            // Status, Cause, EPC, Count, Compare, BadVAddr, ...
    FpuState fpu;              // 32 x f32, ACC, FCR31 (non-IEEE PS2 semantics)
    Vu0MacroState vu0;         // VF[32] x 4 f32, VI[16], ACC, Q, P, flags (COP2 macro mode)
    std::uint64_t cycles;      // retired-instruction based cycle estimate
    ExitReason exitReason;
};
```

The layout is fixed and documented (offsets asserted with `static_assert`) because generated code
addresses fields by offset. Host register layout is never assumed to match it.

## 3. Pipeline

1. **Lookup** `pc` in the code cache (hash map guest PC -> host entry). Hit: call it.
2. **Discover** a translation block: decode forward from `pc` until a branch/jump plus its delay slot,
   `syscall`/`break`/`eret`, an unsupported instruction, a page boundary, or a size limit (initially
   64 instructions). Function-level regions come later (section 8).
3. **Validate**: every instruction must decode to a known form; reserved/unknown encodings end the
   block before them and fall back to the interpreter at that PC.
4. **Lift** to IR: one IR op list per guest instruction, with explicit delay-slot ordering.
5. **Optimize** at IR level (later): dead flag/register-write elimination, constant propagation for
   `lui/addiu` pairs, load/store fast paths.
6. **Emit LLVM IR**: one function `void block_XXXXXXXX(EEState*, GuestMemory*)`. Guest registers are
   loaded lazily into SSA values and stored back at exits.
7. **Compile** with ORC `LLJIT` (one `JITDylib` per cache generation, `ThreadSafeModule` per block or
   per batch). Look up the symbol and record it.
8. **Execute**. The block returns to the dispatcher with `pc` set (no host-stack growth). Direct
   block linking (patching exits to jump straight to the next block) is a later optimization.

## 4. Semantics that need care

* **Delay slots**: the slot instruction executes after the branch condition is evaluated and before
  control transfers. Branch-likely (`beql`, `bnel`, ...) annul the slot when not taken. A branch in a
  delay slot is architecturally undefined: stop translation and let the interpreter raise a
  diagnostic.
* **Indirect jumps** (`jr`, `jalr`): exit to the dispatcher with the computed target. `jalr` writes
  the return address (PC + 8) before the slot executes.
* **Calls/returns**: `jal` writes `$ra`; returns are just `jr $ra` (no host call stack mirroring at
  first).
* **Jump tables**: discovered as indirect jumps; handled by the dispatcher. No table recovery is
  required for correctness.
* **Self-modifying code**: guest pages containing translated code are tracked; stores to them (from
  the EE or from DMA) invalidate overlapping blocks. Cheapest correct first version: per-4 KiB page
  "has code" bitmap checked on store slow path, plus hash check of the block's guest bytes on entry
  when a page is marked dirty.
* **Exceptions**: integer overflow (`add`, `addi`, `sub`, `dadd`...), address errors, TLB misses
  (game runs in kseg0/kuseg mapped RAM; TLB behaviour to be measured), `syscall`, `break`, and
  `teq`-style traps exit the block with precise state (PC of the faulting instruction, BD bit in
  Cause when in a delay slot).
* **Memory**: all guest accesses go through `GuestMemory`. Fast path: direct pointer into the 32 MiB
  RDRAM array for kuseg/kseg0/kseg1 addresses; slow path call for scratchpad (0x70000000),
  hardware registers (0x10000000, 0x12000000) and unmapped addresses. Unaligned `lwl/lwr/ldl/ldr/
  sdl/sdr` implemented exactly.
* **128-bit**: `lq`/`sq` (address forced to 16-byte alignment), MMI (`paddw`, `pcpyld`, `pmaddw`...)
  operate on full 128-bit registers; most 64-bit ops sign-extend into the low 64 bits and leave the
  upper 64 bits unchanged. This must be checked instruction by instruction against hardware
  documentation and a reference emulator, and recorded in `docs/mips-r5900.md`.
* **FPU**: the PS2 FPU is not IEEE 754 (no NaN/Inf, denormals flush to zero, clamping to max float,
  round toward zero). Implement as explicit helper semantics; do not map directly to host `float`
  operations without clamping.
* **COP2 (VU0 macro)**: `lqc2/sqc2`, `qmfc2/qmtc2`, `vadd`... implemented through a VU0 semantic
  library shared with the VU0 micro-mode interpreter.
* **COP0**: `mfc0/mtc0`, `eret`, `ei/di`, `sync`, `cache` mostly go through helper calls.

## 5. Interpreter (reference and fallback)

Built first (Phase 2) on the same `EEState`/`GuestMemory`. It defines the semantics. The JIT is only
allowed to compile an instruction after the interpreter implements it and its tests pass.

## 6. Differential testing (AGENTS.md 12.2)

* Per instruction: randomized and edge-case register states (0, -1, INT_MIN, sign boundaries,
  NaN-like float bit patterns), single-instruction programs, run via interpreter and JIT, compare
  every guest-visible field and touched memory.
* Per block: generated straight-line and branchy sequences (with delay slots and likely branches).
* Golden tests: small hand-written guest programs with known results (independent of both engines).
* A "lockstep" mode in the runtime runs each block both ways and stops at the first difference.

## 7. Code cache

Key: `(guest start PC, guest bytes hash, block length, compiler version, IR version, host target triple
and CPU features, LLVM version)`. In-memory map first. Persistent cache (later): an on-disk index plus
object files emitted by the JIT at run time, loaded into ORC with the same validation keys; any
mismatch discards the entry. Metrics: compile time per block, cache hit rate, invalidations.

## 8. Milestones inside Phase 3

1. `LLJIT` smoke test: compile and run a hand-built LLVM IR function from C++ (no guest code).
2. Lift and run straight-line integer ALU blocks; differential tests pass.
3. Branches, delay slots, branch-likely, `j/jal/jr/jalr`; dispatcher loop.
4. Loads/stores with the RDRAM fast path; unaligned accesses.
5. HI/LO, mult/div (incl. R5900 three-operand `mult` and pipeline 1 variants).
6. Exceptions and precise state; `syscall` exits to a kernel HLE stub.
7. A controlled test ELF (built for the purpose, not game code) runs identically under interpreter and
   JIT: Phase 3 acceptance criterion.
8. MMI, FPU, COP2 in later steps, each gated by interpreter tests.

Later: function-level regions, register allocation across blocks, block linking, background
compilation threads, ARM64 host (LLVM AArch64 target) for macOS/Android.

## 9. Open questions

* ~~LLVM version to pin~~ **Decided 2026-12-06: LLVM 23.1.7** (latest stable), official prebuilt
  Windows package first, local build of the same tag as fallback (`docs/build-instructions.md`).
  Still to check: the package ships ORC headers and static libs usable with MSVC `/MD`.
* Compile latency budget per block; whether a fast tier (interpreter or a simple template JIT) is
  needed while LLVM compiles in the background.
* How much of the EE timing model the game depends on (VSync waits, timers, DMA completion).
