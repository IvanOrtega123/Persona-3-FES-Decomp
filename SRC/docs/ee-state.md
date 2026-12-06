# Guest EE core state (`runtime/ee`)

Header: `runtime/ee/include/p3fes/ee/ee_state.hpp`. CMake target: `p3fes_ee_state`. Tests:
`runtime/ee/tests/test_ee_state.cpp` (ctest name `runtime.ee_state`).

This module only *describes* the guest-visible state of the Emotion Engine core. It executes
nothing. The reference interpreter and the JIT (docs/jit-design.md) both operate on one `EEState`,
so differential tests can compare them with `diffStates`.

## Contents

| Part | Field | Notes |
| --- | --- | --- |
| GPRs | `gpr[32]` (`GuestGpr`, 128-bit, 16-byte aligned) | Lane accessors `u8/u16/u32/u64(lane)`, lane 0 = least significant. `setSext32` does the conventional 32-bit result write (sign-extend into the low doubleword, upper doubleword untouched). |
| HI/LO | `hi`, `lo` (128-bit) | Low doubleword = pipeline-0 HI/LO; high doubleword = HI1/LO1 (`mult1`, `div1`, `madd1`...). Views `hi0()/lo0()/hi1()/lo1()`. |
| SA | `sa` | Shift-amount register for `qfsrv`. |
| Control flow | `pc`, `nextPc`, `inDelaySlot` | `pc` = next instruction to execute; `nextPc` = the one after (target of a taken branch while `pc` is its delay slot); `inDelaySlot` lets exceptions set `Cause.BD`. |
| COP0 | `cop0.r[32]` indexed by `mfc0` number (`Cop0Reg`), sub-registers of $24/$25 (`bpc`, `iab`..`dvbm`, `pccr`, `pcr0/1`), `tlb[48]` | Bit constants in `status::`, `cause::`, codes in `ExcCode`. |
| FPU | `fpu.fpr[32]`, `fpu.acc`, `fpu.fcr0`, `fpu.fcr31` | Raw bits. FCR31 bit constants in `fcr31::`. |
| VU0 (macro) | `vu0.vf[32]`, `vu0.acc`, `vu0.ccr[32]` | `ccr` is the `cfc2/ctc2` space: 0..15 = vi0..vi15, 16..31 = control registers (`Vu0Ctrl`: Status, MAC, Clipping, R, I, Q, TPC, CMSAR0, FBRST, VPU_STAT, CMSAR1). |
| Bookkeeping | `retired`, `exitReason` | `exitReason` values belong to the executor (interpreter/dispatcher), not to this module. |

## Implementation decisions

* **Raw bits everywhere.** FPU and VU registers are `std::uint32_t`, never host `float`: the EE is
  not IEEE 754 (no NaN/Inf, denormals flushed to zero, round toward zero), so a host float round
  trip could change a value. `bitsToFloat` / `floatToBits` exist for diagnostics only.
* **HI/LO are 128-bit**, not four separate 64-bit fields as sketched in docs/jit-design.md section 2.
  This matches `pmfhi/pmflo/pmthi/pmtlo` and `pmfhl/pmthl`, which treat HI and LO as 128-bit
  registers, and keeps HI1/LO1 at fixed offsets (+8).
* **Hardwired registers are stored.** `$zero`, `$vf0` = (0,0,0,1.0) and `$vi0` are ordinary
  storage; writers must discard writes. `enforceHardwired()` restores them.
* **No P register.** The EFU (and its P register) exists only on VU1; VU0 macro mode has none,
  so the field sketched in jit-design.md was dropped.
* **Fixed layout.** `EEState` is standard-layout and trivially copyable (snapshots are a `memcpy`).
  Offsets are exported in `EEStateLayout` and pinned with `static_assert`; any change must bump
  `kEEStateLayoutVersion` because generated code and persistent JIT cache metadata depend on it.
  The host must be little-endian (`static_assert`), which holds for x86-64 and ARM64.
* **Reset is a CPU reset, not program start.** `resetPowerOn` models power-on (pc = 0xBFC00000 by
  default). The state an ELF sees after the BIOS kernel starts it (user-mode Status, `sp`, `gp`,
  argc/argv) is the job of the loader / kernel HLE.

## Unverified values (hypotheses)

These come from PCSX2's `cpuReset` and general R5900 documentation. They are not measured on
hardware and must be confirmed before anything depends on them:

| Value | Constant | Source |
| --- | --- | --- |
| PRId = 0x00002E20 | `kPRIdValue` | PCSX2 |
| FCR0 = 0x00002E00 | `kFcr0Value` | PCSX2 |
| FCR31 at reset = 0x01000001 | `kFcr31Reset` | PCSX2 (bit 24 and bit 0 meaning not documented here) |
| Status at reset = CU0|CU1|CU2|BEV|ERL (0x70400004) | `kStatusReset` | PCSX2 |
| Random at reset = 47 | in `resetPowerOn` | R4000-family convention (counts down from the last TLB index) |
| VU0 R at reset = 1.0 bits | in `resetPowerOn` | assumption: R always carries the exponent of 1.0 |
| FCR31 flag bit positions (C=23, I/D/O/U=17..14, SI/SD/SO/SU=6..3) | `fcr31::` | EE Core User's Manual, cross-checked against PCSX2 |

## Open items

* Count/Compare timer and interrupt pending bits are plain storage; their behaviour belongs to the
  scheduler/interrupt work.
* COP0 $24/$25 sub-register selection is not split by the decoder yet (docs/mips-r5900.md); the
  storage for every sub-register is already here.
* VU0 micro-mode state (VU0 data/micro memory, pipeline state) is out of scope; it will live with
  the VU0 module, not in `EEState`.
