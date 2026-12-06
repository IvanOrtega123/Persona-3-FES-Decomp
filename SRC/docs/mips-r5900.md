# MIPS R5900 instruction set: decoder reference

Covers AGENTS.md section 6.3 and task P2-1/P2-2. Code: `compiler/mips-decoder` (library `p3fes_mips`).
Tests: `tests/compiler/test_r5900_decoder.cpp`.

## Scope

The decoder turns one 32-bit little-endian word and its address into an `Instruction`: the operation,
the raw fields, sign/zero-extended immediates, flags for control-flow analysis, and disassembly text. It
has no CPU state and no memory, and it does not execute anything. Execution semantics belong to the
reference interpreter (P2-4) and the JIT (Phase 3).

The R5900 is **not** treated as a generic MIPS: the tables are the EE's own.

| Area | Decoded | Not on the EE (decoded as `invalid`) |
| --- | --- | --- |
| Primary opcodes | MIPS III integer subset, `lq`/`sq` (0x1E/0x1F), `lqc2`/`sqc2`, `cache`, `pref` | COP3 (0x13), 0x1D, `ll`, `sc`, `lld`, `scd`, `lwc2`, `swc2`, `ldc1`, `sdc1` |
| SPECIAL | incl. 3-operand `mult`/`multu`, `mfsa`/`mtsa`, `sync.l`/`sync.p` | `dmult`, `dmultu`, `ddiv`, `ddivu`, functs 1, 5, 14, 21, 53, 55, 57, 61 |
| REGIMM | branches, branch-and-link (likely), traps, `mtsab`/`mtsah` | other `rt` values |
| MMI (0x1C) | `madd[u][1]`, `mult[u]1`, `div[u]1`, `mfhi1`..`mtlo1`, `plzcw`, `pmfhl.{lw,uw,slw,lh,sh}`, `pmthl.lw`, parallel shifts, MMI0/1/2/3 (all defined sub-ops) | undefined sub-ops |
| COP0 | `mfc0`, `mtc0`, `bc0f/t/fl/tl`, `tlbr`, `tlbwi`, `tlbwr`, `tlbp`, `eret`, `ei`, `di` | other formats |
| COP1 (FPU) | single precision only, incl. EE-specific `adda/suba/mula/madd/msub/madda/msuba.s`, `rsqrt.s`, `max.s`, `min.s`, `c.f/eq/lt/le.s`, `cvt.w.s`, `cvt.s.w` | D and L formats, other compares |
| COP2 | `qmfc2`, `cfc2`, `qmtc2`, `ctc2` (with `.i` interlock bit), `bc2*`, all VU0 macro-mode operations (special1 and special2 tables, including broadcast, Q/I, ACC forms, integer ops, `vcallms`/`vcallmsr`, random-number ops) | undefined function codes |

351 operations in total (plus `invalid`), each with exactly one table entry and at least one test
vector. The test "every defined instruction has a test vector" enforces that.

## Conventions

* **Non-canonical encodings.** When a word decodes to a defined instruction but a field that
  instruction does not use is non-zero (for example `rs` on `sll`, `sa` on `addu`, `ft` on `mov.s`), the
  instruction is still decoded and `nonCanonical` is set. The hardware ignores those bits; assemblers
  never produce them. Control-flow analysis treats them as evidence of data.
* **`sqrt.s` reads `ft`**, not `fs` (EE-specific); the disassembly prints `sqrt.s $fd, $ft`.
* **COP0 sub-functions on registers 24/25** (debug and performance counters, such as `mfbpc`, `mfps`,
  `mfpc`) are decoded as plain `mfc0`/`mtc0` with the register number; the selector bits are not
  interpreted yet. Recorded as an open item for the interpreter.
* **VU0 fields** in macro mode: `ft` = bits 20..16, `fs` = 15..11, `fd` = 10..6, `dest` = 24..21 (x is
  bit 24), broadcast component = funct & 3, `fsf` = bits 22..21, `ftf` = bits 24..23. Special2 index =
  `sa * 4 + (funct & 3)`.
* **Targets.** Branches: `address + 4 + (simm << 2)`. Jumps: upper 4 bits of `address + 4` and
  `index << 2`.
* **Block ends** (`endsBlockUnconditionally`): `j`, `jr`, `eret`, and always-taken branches
  (`beq/beql` with `rs == rt`, `bgez/bgezl $zero`). Calls (`jal`, `jalr`, `bgezal $zero`) are not ends;
  `syscall`/`break` are not ends.
* **Text** uses ABI register names (`zero`, `at`, `v0`... `ra`), `$fN`, `$vfN`, `$viN`, hexadecimal
  immediates and 8-digit targets. It is for people and tests; nothing parses it back.

## Sources and cross-checks

* Encodings: Sony "EE Core Instruction Set Manual" and "VU User's Manual" (macro-mode tables), as
  summarized in public references. **Fact** for every entry: it has a unit test vector.
* Cross-checked by reading, not copied: the census-limited decode tables of
  [C-GBL/P3FES-Decompilation](https://github.com/C-GBL/P3FES-Decompilation) `recomp/src/r5900_decode.h`
  (MMI0-3, COP1 S, VU special1/special2 layouts agree with ours for every entry they define). Their
  census of the USA executable reports 0 undefined words over 1,194,277 function words with a table of
  the same shape.
* Real data (**observed**, 2026-12-06): function discovery over the European executable decoded every
  word on every control-flow path of 14,617 of 14,618 discovered functions without an undefined or
  non-canonical word. The one exception is a hand-written routine at 0x004FFC98 that runs into an
  inline constant table (`0x00FF00FF` words at 0x004FFD40), which is data, not a decoder error.
* Literal words from real code anchor the tests (`nop`, `jr ra`, `addiu sp, sp, -0x10`, `lq/sq/ld/sd ra`,
  `vnop` = 0x4A0002FF, `vwaitq` = 0x4A0003BF).

## Tools

```powershell
p3fes-disasm <elf> <start> <end|+count> [--symbols <symbol_addrs.txt>]
```

Prints `ADDRESS: WORD  text` for each word, labels functions and `jal` targets from a splat-style
symbol file, and marks non-canonical words.

## Open items

* Interpreter semantics: done in `docs/interpreter.md` (P2-4); differential tests against the JIT
  follow in Phase 3.
* COP0 debug/performance-counter selectors (see above).
* A second independent decoder oracle (for example binutils `mips64r5900el-ps2-elf-objdump`) for a
  whole-executable comparison, as the C-GBL project did for the USA build.
