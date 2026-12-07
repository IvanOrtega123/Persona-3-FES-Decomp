# EE reference interpreter

Covers task P2-4 and AGENTS.md section 6.8. Code: `runtime/interpreter` (library `p3fes_interpreter`).
Tests: `runtime/interpreter/tests` (`runtime.interpreter` in ctest).

The interpreter executes decoded R5900 instructions on `ee::EEState` (docs/ee-state.md) and
`runtime::GuestMemory` (docs/guest-memory.md). It is the **semantic reference** for the JIT: the JIT
may only compile an instruction once the interpreter implements it and its tests pass
(docs/jit-design.md section 5), and interpreter-vs-JIT differential tests compare against it. It is
not the final execution engine and has no performance goals.

## Scope and status

| Group | Status |
| --- | --- |
| Integer ALU, shifts, compares, `movz/movn`, SA register | implemented |
| Branches, jumps, delay slots, branch-likely, links | implemented |
| `syscall`, `break`, traps, overflow, reserved instruction | raise precise exceptions |
| Loads/stores incl. `lwl/lwr/ldl/ldr/swl/swr/sdl/sdr`, `lq/sq`, `lwc1/swc1`, `lqc2/sqc2` | implemented |
| HI/LO and HI1/LO1 (`mult`, `div`, `madd`, `*1` forms) | implemented |
| MMI (all of MMI0-3, `pmfhl`, `pmthl`, parallel shifts, `qfsrv`, `plzcw`) | implemented |
| COP0 moves, `eret`, `ei/di`, TLB register ops, `cache` | implemented (see limits) |
| COP0 `bc0*` | needs `Environment::cpcond0` (DMA status); stops as Unimplemented without it |
| COP1 FPU (all single-precision ops, flags, compares, `bc1*`) | implemented with PS2 rules |
| COP2 transfers, `bc2*`, all VU0 macro-mode operations | implemented |
| `vcallms/vcallmsr`, `ctc2` to TPC/FBRST/VPU-STAT/CMSAR1 | need the VU module (hooks); stop as Unimplemented |
| `vlqi/vsqi/vlqd/vsqd/vilwr/viswr` | need `Environment::vu0Data` (4 KiB) |

All 351 decoded operations are executed by at least one test; `test_main.cpp` fails the run if any
operation has no successful execution (exception-raising ops count when they raise their defined
exception).

## Interface

```cpp
p3fes::interp::Interpreter cpu(state, memory, env, options);
StepResult r = cpu.step();          // fetch at state.pc, decode, execute
StepResult r = cpu.execute(insn);   // an already decoded instruction at state.pc
StepResult r = cpu.run(n);          // until something stops it or n instructions retire
```

`StepResult::reason` is `None`, `Exception`, `Unimplemented` or `BranchInDelaySlot`; it is also
written to `EEState::exitReason` (the executor owns those values). `EEState::retired` counts completed
instructions.

**Control flow** follows the EEState convention (`pc`, `nextPc`, `inDelaySlot`). A taken branch sets
`nextPc` to the target and `inDelaySlot`; a not-taken branch still runs its slot with
`inDelaySlot` set; a not-taken branch-likely skips the slot. A branch or jump in a delay slot is
architecturally undefined: the interpreter refuses it (`BranchInDelaySlot`) without executing it.
`eret` has no delay slot.

**Exceptions are precise**: every check happens before the first guest-visible write, so a stopped
instruction leaves state as it was (pc at the faulting instruction). By default the interpreter
reports the exception and returns, so an HLE kernel or a test decides what happens (a `syscall`
handler resumes at `pc + 4`). With `Options::deliverExceptions` it calls `enterException()`:
Cause.ExcCode/CE/BD, EPC (only when Status.EXL was clear; the branch address for a delay slot),
BadVAddr for address and TLB errors, Status.EXL, and the vector: `0x80000000` TLB refill (TLBL/TLBS
with EXL clear), `0x80000180` common, `0x80000200` interrupt, or `0xBFC00200 +` offset when Status.BEV
is set. Coprocessor usability is checked (CU1 for COP1, CU2 for COP2, CU0 for COP0 outside kernel
mode) and raises CpU with Cause.CE.

**Hardwired registers**: writes to `$zero`, `$vf0` and `$vi0` are performed and undone by
`EEState::enforceHardwired()` after each instruction.

**Memory**: accesses go through `GuestMemory` with natural alignment. Misaligned → AdEL/AdES.
Unmapped → TLBL/TLBS (the fixed memory model has no TLB; an unmapped kuseg address takes a TLB miss
on the EE). `lq/sq` clear the low four address bits; `lqc2/sqc2` do not and raise an address error.
Partial word/doubleword accesses are done as aligned read, merge, aligned write; a partial store
therefore also *reads* the aligned word (visible only for MMIO, which these instructions should not
target).

## Semantics notes and evidence

Each note says where the behaviour comes from. "Manual" = Sony EE Core / VU User's manuals as
summarized in public references; "PCSX2" = the PCSX2 interpreter (`pcsx2/R5900OpcodeImpl.cpp`,
`MMI.cpp`, `FPU.cpp`, `VUops.cpp`, `VUflags.cpp`, master branch read 2026-12-06), an implementation and
not a hardware measurement. Nothing was copied from PCSX2; only behaviour was compared.

### Integer (confirmed by the manual, matches PCSX2)

* 32-bit results are sign-extended into bits 63..0; bits 127..64 of the destination are left
  unchanged by every non-MMI instruction (EEState convention, docs/ee-state.md).
* `add/addi/sub` and `dadd/daddi/dsub` raise Ov and write nothing; the 32-bit forms use the low word
  of the source registers.
* `mult/multu/madd/maddu` (and `*1`): LO and HI receive the sign-extended low/high words of the
  64-bit result (also for unsigned forms); the three-operand form writes LO to `rd`.
* **Division** (`div`, `div1`, `pdivw`, `pdivbw`): divide by zero gives LO = -1 if the dividend is
  non-negative else 1, HI = dividend; `INT_MIN / -1` gives LO = INT_MIN, HI = 0. Unsigned divide by
  zero gives LO = 0xFFFFFFFF, HI = dividend. *Observed in PCSX2*; consistent with other MIPS cores,
  not verified on an EE.
* **SA register** holds a byte count: `mtsab` = `(rs ^ imm) & 15`, `mtsah` = `((rs ^ imm) & 7) * 2`,
  `qfsrv` shifts `rs:rt` right by `SA * 8` bits. *Hypothesis* (PCSX2's encoding): only `mtsa/mfsa`
  of a value not produced by `mtsab/mtsah` would expose a different internal encoding.
* **Unaligned**: a partial `lwr` (offset ≠ 0) leaves bits 63..32 unchanged; a full one
  sign-extends. `lwl` always sign-extends. (MIPS III rule; matches PCSX2.)

### MMI

Lane layouts follow the manual and agree with PCSX2 for every instruction. Points worth noting:

* `pabsw/pabsh` saturate the most negative value to the most positive.
* `pmaddh/pmsubh/pmulth`: products go to LO.w0, LO.w1, HI.w0, HI.w1, LO.w2, LO.w3, HI.w2, HI.w3;
  `rd` receives LO.w0, HI.w0, LO.w2, HI.w2.
* `phmadh/phmsbh`: the odd words of LO/HI receive the second product (`phmadh`) or its complement
  (`phmsbh`). *Observed by the PCSX2 project ("undocumented behaviour"), not in the manual.*
* `pmaddw/pmsubw/pmadduw`: implemented as the documented 64-bit accumulate of HI.w:LO.w. **Open:**
  PCSX2 applies an extra hardware-derived adjustment to `pmaddw`/`pmsubw` HI results in some operand
  cases (division by 0xFFFFFFFF and a `+0x70000000` correction); its origin is undocumented. Not
  reproduced; to be measured on hardware.
* `pmfhl.slw` saturates the 64-bit HI.w:LO.w to 32 bits and sign-extends; `pmfhl.sh` saturates each
  word to 16 bits.

### COP0

* `mfc0/mtc0` on register 24 select the breakpoint registers by instruction bits 2..0 (`mfbpc` 0,
  `mfiab` 2, `mfiabm` 3, `mfdab` 4, `mfdabm` 5, `mfdvb` 6, `mfdvbm` 7) and on register 25 select PCCR
  (bit 0 clear) or PCR0/PCR1 (bit 1). *From the manual's encodings as recalled; to verify against the
  manual tables* (also an open item in docs/mips-r5900.md).
* PRId and BadVAddr are read-only; writing Compare clears Cause.IP7. Other registers store the value
  as written. **Count does not advance**: timing belongs to the scheduler (Phase 4).
* `ei/di` act when Status.EDI is set or the CPU is in kernel mode, otherwise do nothing.
* `tlbr/tlbwi/tlbwr/tlbp` move between the COP0 registers and `cop0.tlb[]`. The memory model does
  not consult the TLB (docs/guest-memory.md), so TLB writes have no effect on translation.
* `cache`, `pref`, `sync` have no effect: no caches are modelled and the interpreter decodes from
  memory on every fetch, so self-modifying code needs no invalidation here.

### Floating point (COP1 and VU0)

Shared core: `ps2_float.hpp`.

* **Operands**: exponent 0 (zero or denormal) reads as a signed zero; exponent 255 is a normal
  number (1.m × 2^128), not Inf/NaN. *Manual.*
* **Rounding**: toward zero to 24 bits. *Manual.* Implemented with exactly converted host doubles
  plus bit truncation, with a sticky substitute for additions whose exponents differ by more than
  29, so host rounding modes never matter. Division and square root are exact enough for truncation
  (argument in `ps2_float.cpp`); `rsqrt` uses two host roundings and may differ in the last bit.
* **Overflow** clamps to ±0x7FFFFFFF (the largest PS2 value) and reports O; **underflow** of a
  non-zero result gives a signed zero and reports U. *Manual.* PCSX2 clamps to ±0x7F7FFFFF (the
  largest IEEE value) and treats exponent-255 inputs as ±0x7F7FFFFF: **these differ from us
  deliberately**; differential tests against PCSX2 must account for it.
* **Known hardware deviation not modelled**: the real EE adder and multiplier are reported (PCSX2
  research) to differ from exact round-toward-zero by one unit in the last place for some operand
  pairs. Unknown until measured; recorded as an open item.
* `madd/msub` (FPU and VU) round the product first, then add (two operations, as PCSX2).
* FPU flags: arithmetic (`add, sub, mul, madd, msub` and `*a` forms) clears O and U, then sets O|SO
  or U|SU. `abs, neg, max, min` clear O and U. `div` sets D|SD (x/0) or I|SI (0/0) with result
  ±max (XOR of signs) and does not touch O/U. `sqrt` and `rsqrt` clear I and D first; a negative
  operand sets I|SI and uses its magnitude; `sqrt(±0)` = +0; `rsqrt` by zero gives ±max with the sign
  of `fs`. *PCSX2's reading of the EE Instruction Set Manual; not measured.*
* `c.eq/lt/le.s` compare values (±0 and denormals equal). `max/min` order raw bits as sign-magnitude
  integers. `cvt.w.s` truncates and saturates at ±2^31. `cvt.s.w` rounds toward zero
  (*hypothesis*: PCSX2 uses round-to-nearest here).
* `cfc1` reads FCR0 or FCR31 (other numbers read 0); `ctc1` writes only FCR31, unmasked.

### VU0 macro mode

* Macro instructions complete immediately: results, Q and the MAC/status/clip flags are visible to
  the next instruction. No VU pipeline, stall or `.i` interlock is modelled (macro mode stalls the EE
  until results are ready, so ordering is preserved).
* **MAC flag** (vi17): replaced by each FMAC operation; only written lanes set bits (x is the high
  bit of each nibble). Per lane: S from the result sign (including -0), Z for zero, O for overflow,
  U and Z for underflow. **Status** (vi16): bits 0..3 = OR of the MAC Z/S/U/O groups, bits 6..9
  accumulate them; `vmax/vmini/vabs/vmove/vmr32/vftoi/vitof/vclip` do not touch MAC. *Manual layout;
  per-lane rules as in PCSX2's `VUflags.cpp`.*
* **FDIV** (`vdiv/vsqrt/vrsqrt`) clears status I/D, then sets I+IS (0/0, negative root) or D+DS
  (x/0); results by zero are ±max. `vsqrt(±0)` = +0.
* `vclipw` shifts the 24-bit clip flag left by 6 and sets +x/−x/+y/−y/+z/−z against |w|, with a
  denormal w treated as the largest denormal (PCSX2's model).
* `vftoiN/vitofN` scale by 2^N, truncate, saturate; `vitof` rounds toward zero (*hypothesis*).
* `vopmula/vopmsub` write x, y, z (outer product) regardless of `dest`.
* VU0 data memory addresses are `vi * 16` wrapped to 4 KiB; `vlqd/vsqd` pre-decrement, `vlqi/vsqi`
  post-increment (not when the index is vi0). VU1 registers mapped into VU0's address space are not
  modelled.
* `vrnext` steps a 23-bit LFSR (feedback = bit 4 XOR bit 22) as PCSX2 does. *Unverified*; the real
  generator's taps are unknown.
* `ctc2`: vi1..vi15 keep 16 bits; status writes only the sticky bits 6..11; MAC is read-only; clip
  keeps 24 bits; R keeps 23 mantissa bits with the exponent of 1.0; CMSAR0 keeps 16 bits; reserved
  registers ignore writes. TPC/FBRST/VPU-STAT/CMSAR1 go to `Environment::vu0ControlWrite`, which
  updates the control registers itself (docs/vu-architecture.md).
* `bc2f/bc2t` read `Environment::cpcond2`; without it VU0 is never busy, which is exact while
  `vcallms` is not supported.

## Fast interpreter

`FastInterpreter` (`fast_interpreter.hpp`) executes the same semantics faster; it is still an
interpreter (C++ switching on decoded operations), **not** the JIT of [jit-design.md](jit-design.md).

* **Decode cache** (`CodeCache`): decoded instructions for code in RDRAM's kuseg view, in 4 KiB
  pages allocated on first use. Every fetch re-reads the guest word and compares it with the cached
  one, so code changed by anyone (loaders, DMA, guest stores into code) is decoded again on its next
  execution. Code outside RDRAM's kuseg view runs through `Interpreter::step()`, one instruction
  per slice.
* **Fast path**: shifts, 32/64-bit add/subtract without traps, logic, `lui`, set-less-than,
  `movz/movn`, `mfhi/mflo/mult/multu`, `pand/por/pxor/pnor/pcpyld/pcpyud`, all branches and jumps
  except the linking branches and `bc0*/bc2*`, `lb..ld/lq` and `sb..sd/sq` to RDRAM and the
  scratchpad, `sync`, `pref`, and with COP1 usable `lwc1/swc1/mfc1/mtc1/mov.s/bc1*`. Everything else, every misaligned or non-RAM access and every branch in a delay
  slot goes to `Interpreter::execute()` unchanged.
* **Slices**: `run(budget)` executes at least one instruction and stops after `budget`, before a
  stop address (`CodeCache::addStop`, plus one per-interpreter address honoured outside delay
  slots), before leaving RDRAM's kuseg view, before a load/store whose address is MMIO, after an
  MMIO access, after COP0 operations other than `mfc0` and `cache` (which change nothing outside
  the core in this model), `ctc2`, `vcallms/vcallmsr`, and after an instruction that
  stops. The first instruction of a slice is never held back.
* **Tests**: `tests/test_fast.cpp` runs 300 random programs (fast-path and reference-path
  operations, RDRAM/scratchpad/uncached-mirror/MMIO accesses, branches, jumps, overflow traps,
  random slice budgets and stop addresses) on two machines and requires identical EEState, data
  memory and step results after every slice; plus the slice rules, re-decoding and exceptions.

## Open items

* Hardware measurements for: FPU/VU add and multiply last-bit deviations, `pmaddw/pmsubw`
  adjustment, `cvt.s.w`/`vitof` rounding, FPU flag clearing rules, `vrnext` taps, MMIO behaviour of
  partial stores.
* COP0 Count/Compare timing and interrupt delivery (scheduler, Phase 4).
* VU0 micro mode (`vcallms`) and VU0/VU1 control side effects (Phase 4 VU interpreters).
* CPCOND0 from the DMA controller (Phase 4).
* A first golden program (a counted loop with a branch delay slot) runs end to end in
  `interp.golden_loop_program`; larger golden programs and the interpreter-vs-JIT differential
  harness come with Phase 3.
