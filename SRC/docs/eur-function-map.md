# USA → Europe function map (SLUS_216.21 → SLES_553.54)

Date: 2026-12-06 (placement by discovery added the same day). Tool: `p3fes-funcmap` (`tools/function-mapper`). Reference symbols:
[Megami-Decomps/p3fes-decomp](https://github.com/Megami-Decomps/p3fes-decomp) (CC0), commit `1406445`,
`config/symbol_addrs.txt` (12,873 functions for the USA executable, 1,645 with real names).

## Main finding

The European executable is **the same build of the game code as the USA one, with small insertions**.
Function order is identical; EUR addresses equal USA addresses plus an offset that starts at 0 and grows
in steps to +0x2240 by 0x45B830 (USA), then stays there to the end of the main code range. There are 44
offset runs (`config/usa_to_eur_delta_runs.json`). Selected runs:

| USA range | EUR = USA + | Functions |
| --- | --- | ---: |
| 0x00100218-0x00104420 | 0x0 | 71 |
| 0x00166a50-0x001870e0 | 0x1730 | 437 |
| 0x0019beb0-0x0020c320 | 0x1770 / 0x1780 | 986 |
| 0x002d21e0-0x00388000 | 0x1b50 | 1,505 |
| 0x003c91b0-0x0040e710 | 0x1cd0 | 530 |
| 0x0045b830-0x005a1b58 | 0x2240 | 4,986 |

Status: **Observed** (structural evidence below; instruction bytes of the two builds were not compared,
because the USA executable is not available locally).

## Method

1. Collect every `jal` target in the EUR image (9,532 distinct). Each is a function entry in the EUR build.
2. For each USA function, every call target within ±0x10000 gives a candidate offset. The USA functions
   in a ±24-function window vote for offsets that put them on a call target. A function takes the
   window's dominant offset if it lands on a call target, or else a runner-up offset with at least 8
   votes and half of the dominant offset's votes.
3. Consecutive matches with the same offset form runs. Inside a run, every span between matches has the
   same length in both builds.
4. Runs of 3+ matches are chained in link order (target addresses must increase with USA addresses).
   The chain covering the most matches is kept; runs that contradict it are dropped.
5. Grades:
   * `span_match`: called in EUR and inside an accepted run.
   * `interpolated`: not called directly, but between two matches of the same accepted run.
   * `call_only`: called in EUR, in a short run that fits between accepted runs. Lower confidence.
   * `unmapped`: no position established (usually near an insertion, or never called).
6. Placement by discovered functions (`placeByDiscovery`, added 2026-12-06). Function starts found in
   the EUR executable itself by control flow (`docs/function-discovery.md`) fill stretches of unmapped
   USA functions between two `span_match`/`interpolated` neighbours:
   * `discovered_size`: the stretch has as many EUR starts as USA functions and this function's span
     (distance to the next function) is equal in both builds; or the EUR stretch has more starts
     (EUR-only functions, or functions the USA list does not name) and exactly one order-preserving
     pairing gives every USA function an equal span, where a USA span may cover several EUR functions.
   * `discovered_order`: equal counts, paired in order, but this function's span differs. Lower
     confidence.
   Ambiguous stretches, or stretches with fewer EUR starts than USA functions, stay unmapped.

## Results

| Grade | Functions | Stack frame in first 4 instructions* | EUR address is a discovered start |
| --- | ---: | ---: | ---: |
| span_match | 8,798 | 77 % | 99.8 % |
| interpolated | 2,674 | 96 % | 97.7 % |
| call_only | 66 | 80 % | 64 of 66 |
| discovered_size | 810 | 98 % | all (by construction) |
| discovered_order | 22 | 100 % | all (by construction) |
| unmapped | 503 | n/a | n/a |

\* Plausibility check only (`addiu $sp,$sp,-N` near the mapped address); leaf functions have no frame.
No EUR address is claimed by two USA functions. Placed: 12,370 of 12,873 (96.1 %); named functions
placed: 1,573 of 1,645. 76 stretches of unmapped USA functions remain.

Outputs:
* `SRC/config/symbol_addrs_sles55354.txt`: mapped functions in splat format. Auto names are rewritten
  to the EUR address (`func_<EUR>`); each line records the USA address and the grade.
* `SRC/config/usa_to_eur_delta_runs.json`: the offset runs.
* `P3FES-Extracted/executable/metadata/usa-to-eur/function_map.json` (schema `p3fes.funcmap/2`): every
  USA function with its EUR address (or null), offset, grade and whether `jr $ra` precedes it, plus the
  discovery cross-check counts.

Reproduce:

```powershell
p3fes-funcmap P3FES-Extracted\executable\main.elf <p3fes-decomp>\config\symbol_addrs.txt P3FES-Extracted\executable\metadata\usa-to-eur
```

## Limitations and open items

* **No instruction-level verification.** A mapping says "same position in the same code order". It does
  not prove the EUR function body is identical. PAL-specific changes (video mode, timing, language
  handling) are expected in the inserted regions and possibly inside mapped functions.
* 503 USA functions remain unmapped, in 76 stretches where the discovered EUR starts do not give one
  unambiguous pairing. Instruction-level comparison (a USA executable, or compiling matched reference
  sources) would settle them.
* EUR-only functions (discovered starts with no USA counterpart) are not listed separately yet.
* Data and global-variable addresses are **not** mapped. The data layout probably differs more: the
  reference splits the USA image into code/data up to offset 0x8ACC80 before BSS, while the EUR
  image's last non-zero byte is at offset 0x6D018C. Why (BSS placement, removed data, different
  section layout) is **unknown**.
* The USA code2 range (`0x77F710+` in the reference) is not matched (9 functions).
* Toolchain: the reference reports mwccps2 3.0.1 b210 for Atlus code; the EUR `.comment` reads
  `MW MIPS C Compiler (2.4.1.01)`. Same build, so probably the same compiler reporting a different
  version string, but unverified.
