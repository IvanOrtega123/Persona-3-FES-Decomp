# Function discovery in the European executable

Task P2-5 (first part) and P0-1c. Code: `compiler/function-analysis` (library `p3fes_funcanalysis`,
no game-specific code). Tool: `p3fes-funcscan`. Tests: `tests/compiler/test_function_discovery.cpp`.
Date of the results below: 2026-12-06, input `SLES_553.54` (European executable).

## Method

Recursive descent over the loaded image with the R5900 decoder (`docs/mips-r5900.md`). A function's body
is everything reached from its start by following branches, jumps and switch tables, without entering
calls, and stopping at other known starts. Every start carries its evidence:

| Evidence | Meaning | Strength |
| --- | --- | --- |
| `entry` | ELF entry point | control flow |
| `call` | target of a `jal` or `bal` found in an accepted body | control flow |
| `tail_jump` | target of a `j` that leaves its function (before its start, or at/after the next known start) | control flow |
| `address_const` | a `lui`+`addiu`/`ori` constant built in accepted code that lands on a function boundary | data flow |
| `data_pointer` | a 32-bit word anywhere in the image equal to a function boundary | data |
| `gap` | the first word after an accepted body (zero padding skipped) when nothing references it | position |

A *boundary* is the end of an accepted body, after skipping zero words (functions are 16-byte aligned
with `nop` padding, **observed**). `address_const`, `data_pointer` and `gap` candidates are only accepted
when their own control flow decodes without undefined or non-canonical words, stays out of other bodies,
and leaves through `jr $ra`, tail jumps to known starts, or a `jr reg` that is not a switch (a tail call
through a function pointer). A candidate with no exit at all (a never-returning loop) must cover every
word up to the next known function. Weaker evidence runs in rounds until nothing changes; within a round
the stronger kinds go first, so each start carries the strongest evidence that found it.

Switch tables follow the compiler's idiom (**observed** in this executable):

```
sltiu at, idx, N ; beq at, zero, default ; lui rA, hi ; addiu rA, rA, lo ; sll idx, idx, 2
addu  rB, idx, rA ; lw reg, off(rB) ; jr reg
```

The table holds N absolute targets, all of which must lie inside the code region and not before the
function start; otherwise the `jr` stays unresolved.

The code region ends where the last function reached by calls ends (`code_end`). Functions after it
that nothing calls are not searched for.

## Results (observed)

| Item | Value |
| --- | ---: |
| Functions | 14,618 |
| by evidence: call / gap / data_pointer / address_const / tail_jump / entry | 6,752 / 4,381 / 2,173 / 1,015 / 296 / 1 |
| Clean (no undefined or non-canonical word on any path) | 14,617 |
| Reach `jr $ra` | 13,607 |
| Body covers every word of [start, end) | 13,678 |
| Bodies overlapping the next function | 0 |
| Switch tables resolved | 546 |
| Unresolved `jr reg` | 22 |
| Code region | 0x00100000-0x005A33A4 |
| Non-zero words in the code region outside every body | 443 (5 stretches) |

For comparison, the USA executable is reported to have 14,420 functions, 553 switch tables and 15
unresolved `jr reg` (C-GBL/P3FES-Decompilation census, IDA). The European build has extra code
(`docs/eur-function-map.md`), so a somewhat higher count is expected; the two numbers were produced
by different tools and are not a strict match.

Cross-check against the USA→Europe map, made from independent evidence (call targets and span
lengths, not control flow):

| Map grade | Mapped address is a discovered start |
| --- | ---: |
| span_match | 8,780 of 8,798 (99.8 %) |
| interpolated | 2,613 of 2,674 (97.7 %) |
| call_only | 64 of 66 |

The remaining disagreements are: 18 `span_match` / 61 `interpolated` addresses either inside a
discovered body (discovery merged two functions; one possible cause is a function whose last call never
returns, not checked case by case) or in the 5 uncovered stretches.

Output: `P3FES-Extracted/executable/metadata/functions.json` (every function with start, end,
evidence, call sites, return/clean/contiguous flags; every switch table).

```powershell
p3fes-funcscan P3FES-Extracted\executable\main.elf P3FES-Extracted\executable\metadata\functions.json
```

## Limitations and open items

* **Hypothesis**: unresolved `jr reg` outside switches are tail calls through function pointers. The USA
  census found this for all its unresolved sites; not verified one by one here.
* A function that ends in a call that never returns falls through into the next function in our model,
  which merges the two unless the next one is known from other evidence.
* `gap` starts are positional evidence: nothing references them in the static image (they may be called
  through pointers computed at run time, or be dead code).
* The 5 uncovered stretches (443 words, all in library code between 0x004FFD44 and 0x00534680) are hand-written or
  data-mixed code. Not analysed yet.
* Not yet cross-checked against Ghidra (planned in `docs/executable-analysis.md`).
