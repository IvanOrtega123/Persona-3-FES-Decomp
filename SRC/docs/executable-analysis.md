# Executable analysis: SLES_553.54 (European boot ELF)

Covers AGENTS.md section 5.2 stage B and section 17, item 6. All "known" facts were read from the
local disc's ELF on 2026-12-06 with an ad-hoc header dump; the planned `elf-analyzer` tool will
reproduce them under test.

## Known (observed in the file)

| Property | Value |
| --- | --- |
| File size | 9,105,948 bytes |
| ELF class / data | ELFCLASS32, little-endian, version 1 |
| Type / machine | ET_EXEC (2), EM_MIPS (8) |
| e_flags | 0x20924000 |
| Entry point | 0x00100008 |
| Program headers | 2 |
| PH0 | PT_LOAD, file offset 0x80, vaddr 0x00100000, filesz = memsz = 0x8AF000, flags RWX (7), align 0x80 |
| PH1 | PT_LOAD, offset 0x8AF080, vaddr 0x009AF000, filesz = memsz = 0, flags RW (6), align 0x10 |
| Sections | 7: null, `main` (PROGBITS, WAX, 0x100000, size 0x6D0200), `.relmain` (REL, size 0, info=1), `heap` (PROGBITS, WA, 0x9AF000, size 0), `.comment`, `.reginfo` (0x70000006), `.shstrtab` |
| `.comment` | `MW MIPS C Compiler (2.4.1.01)` and `PlayStation2`: built with Metrowerks CodeWarrior for PS2 |
| `.reginfo` | gprmask 0xF7FFFFFE, cprmask 0/-1/0/0, gp value 0x007D4FF0 |
| Symbols | None: no `.symtab`, no `.strtab`, no debug information |
| Relocations | `.relmain` exists but is empty |
| Image layout | Code and data share one RWX `main` section. Non-zero bytes end at 0x007D018C; `main` ends at 0x007D0200; 0x007D0200-0x009AF000 is zero-filled and stored in the file (BSS-like). `heap` starts at 0x009AF000 with size 0. |
| Middleware strings | CRI Middleware built Feb-Mar 2005: ADXRT 3020, ADXT 9.44, ADXF 7.30, SJ 6.31, CVFS 2.39, ROFS 1.77, MWSFD 3.50, CRI SFD 1.958, CRI M2V/MPV/MPS 1.958, AHX, AIXP, PS2RNA... |
| IOP modules | Loaded from `cdrom0:\LIB31\<name>.IRX;1` (16 path strings, matching the `LIB31` folder). |
| First words at 0x100000 | `0x00000000 0x00000000` then a run of `0x70xx..28` words starting at the entry point 0x100008 (decode pending; opcode 0x1C is the R5900 MMI space) |

## Relation to the USA build (observed 2026-12-06)

Same game-code build as SLUS_216.21 with small insertions: 12,370 of 12,873 reference functions placed
at USA + 0x0..0x2240 with link order preserved (832 of them through discovered function starts). Highest EUR `jal` target: 0x005A3F20. Details and
limits: `docs/eur-function-map.md`. Metadata from `p3fes-elf info`: XOR word CRC 0xF64A6AE5.

## Unknown or not yet established

* Exact function boundaries. Control-flow discovery finds 14,618 functions with graded start evidence
  (`docs/function-discovery.md`); `gap`/`data_pointer` starts are weaker evidence, and 5 stretches of
  library code (443 words) are not covered.
* Where read-only and writable data begin inside `main`: the segment classification below separates
  code, switch tables and BSS (**observed**) from data, but the boundary between read-only and
  writable data is not established (the section is a single RWX one).
* Whether mapped EUR functions are byte-identical to their USA counterparts (only structural
  evidence so far), and what the inserted EUR code does.
* Function-pointer tables and thread/interrupt entry points (546 switch tables are resolved; 22
  `jr reg` sites are not, presumably calls through function pointers).
* Use of self-modifying code or code loaded at run time (overlays). None identified yet; the `heap`
  section of size 0 suggests the heap is set up at run time.
* Exact R5900 instruction mix: MMI (128-bit) usage, COP1 (FPU) usage, COP2 (VU0 macro mode) usage,
  and VU0/VU1 microprograms embedded as data.
* Kernel syscalls used and their arguments: census done (`p3fes-syscalls`, docs/kernel-hle.md).
* Which IRX modules are loaded in a normal boot: **observed** 14 modules from `LIB31` (docs/iop-hle.md);
  `IRX_NEW` and `FTP_IRX` paths are not used on the boot path seen so far.
* Meaning of e_flags 0x20924000 bits beyond the standard MIPS ISA fields.

## Segments (W1.2)

`p3fes-segments <elf> <out.json> --bss 0x007D0200 0x009AF000 --summary <summary.json>`
(`compiler/function-analysis/segments`) covers the whole image with kinds:

* **observed** (structural): `code` (words reached by control-flow discovery), `padding` (zero words
  between two functions), `jump_table` (read by a recognised switch), `bss` (cleared by crt0:
  **observed** in `p3fes-run`, the crt0 loop clears exactly 0x007D0200-0x009AF000).
* **heuristic** (bytes only, hints not facts): `zero` runs of 16+ bytes, `string` (4+ printable
  ASCII characters ending in NUL at a word boundary), `pointer` (aligned word pointing into the
  image), `float` (finite, magnitude 1e-4 to 1e6, low byte zero), `unknown`.

`config/sles55354.segments.json` is the compact summary committed to the repository (addresses and
byte counts only): 920 ranges; code with padding folded in, jump tables and BSS exact, the rest as
`data` ranges with per-kind byte counts. The full list (92 364 segments) is written to
`P3FES-Extracted/executable/metadata/segments.json`. A built-in check confirms every discovered
function lies in code and no jump table overlaps code.

**Observed** totals (bytes): code 4 794 120, padding 66 880, jump tables 26 820, BSS 1 961 472;
heuristic zero 516 320, string 285 196, pointer 72 564, float 16 004, unknown 1 366 032.
Six data islands lie below the end of code (largest 0x0050F274-0x0050F5E0, 0x00511978-0x00511BA0,
0x005344D8-0x00534680): **Unknown** content; candidates are kernel-patch payloads copied by the SDK
startup and hand-written routines not reached by discovery. Embedded VU microcode is not
identified yet (it is inside the `unknown`/`float` bytes).

## How these will be resolved

1. `tools/elf-analyzer`: parse and validate headers into `executable/metadata/elf.json` (done); dump
   segments (to do).
2. R5900 decoder and conservative recursive-descent function discovery (done, 2026-12-06:
   `docs/mips-r5900.md`, `docs/function-discovery.md`).
3. Ghidra 12.2 project of the same bytes, used to cross-check function boundaries. Names found in
   Ghidra must be backed by evidence (strings, library signatures) and are never invented.
