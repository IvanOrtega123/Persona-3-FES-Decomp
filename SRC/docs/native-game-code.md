# Game code as readable C++ (`game/decomp`)

Started 2026-12-08 after New Game reached free roam (docs/input.md, "New Game path"). Labels follow
AGENTS.md §15 (Fact, Observed, Hypothesis, Unknown, Decision).

## Goal

Turn the game's own code (the Atlus part of SLES_553.54, not RenderWare, CRI or the Sony SDK) into
readable C++ that can **replace** the interpreted MIPS function by function, with every replacement
checked against the original code on the interpreter.

**Decision (owner request, 2026-12-08; form of the code still to be confirmed by the owner):**
"when New Game works and enters gameplay, the next step is putting the game's code into human
readable code". This changes continuation-plan.md §2, which proposed running only the original
code. AGENTS.md §8.6 allows native replacements "when explicitly required"; this is that request.
The original MIPS stays in the image and in the development package, and `--decomp off` (the
default) runs it unchanged.

## Source of the readable code

**Fact:** Megami-Decomps/p3fes-decomp (CC0) is a matching decompilation of the **USA** build
(SLUS_216.21). At its README snapshot (read 2026-12-08, commit `6c03f2f`) 8,238 of 8,245 game-code
functions match byte for byte under Metrowerks mwccps2 3.0.1 b210; vendor code is mostly not
matched.

**Fact (eur-function-map.md):** the European executable is the same build of the game code with
small insertions; `config/symbol_addrs_sles55354.txt` places 12,348 USA functions in it.

So the C exists; the work is bringing it to Europe and to the PC:

1. take the upstream function (its names, types and logic);
2. rewrite it as C++ against the guest interface below (32-bit guest addresses, never host
   pointers); keep the upstream name and cite its unit and USA address;
3. read the European data addresses it needs from the European code that uses them, and record
   them in the bindings with the instruction that proves each one;
4. verify: a differential unit test on the real ELF where the function has no side effects, and
   the shadow verifier on the New Game run for everything.

Upstream structure layouts are **Hypothesis** for Europe until a European access confirms them
(the verifier does, field by field, for everything the function touches).

## Layout

| Where | What |
|---|---|
| `compatibility/hle/include/p3fes/hle/guest.hpp` | `Guest`: guest memory, registers, `call()` into guest code; `Ref<T>` and `Array<T>` |
| `compatibility/hle/include/p3fes/hle/native_functions.hpp` | `NativeFunctions`: the Off / Native / Verify modes and the shadow verifier |
| `game/decomp/` | the readable C++, one file per upstream unit (`g_data.cpp`, `dat_calendar.cpp`); no addresses |
| `game/sles55354/src/sles55354_decomp.cpp` | European entry, data and callee addresses, with evidence |
| `tools/boot-harness` | `p3fes-run --decomp native|verify` |

The game layer stays free of host APIs (AGENTS.md §4) and of region addresses.

## Guest interface

Native code sees the guest only through `hle::Guest`:

* `load<T>` / `store<T>` on 32-bit guest addresses. Misaligned or unmapped accesses throw
  `GuestMemoryFault`, where the original would have raised an address or TLB exception.
* `arg<T>(i)` reads argument *i* from `$a0-$a3, $t0-$t3`; `ret(v)` writes `$v0`, sign-extended
  from 32 bits as MIPS keeps 32-bit values.
* `call(fn, {args})` runs a guest function that has no C++ version yet, on the interpreter, with
  the current `$sp`, returning to the sentinel `0x00000F00` (never executed). `$pc` and `$ra` are
  restored afterwards.
* `Ref<T>` / `Array<T>` read like C (`calendar.daysSinceApr5 = d; flags[idx] |= mask;`) but go to
  guest memory on every access. Array indexing wraps like the MIPS `addu` (no bounds check).

C++ code calls other C++ functions directly; whether the callee is also bound as a replacement does
not matter for the result.

## Shadow verifier (`--decomp verify`)

For a sample of calls (every one of the first `--decomp-verify-first` calls, default 200, then every
`--decomp-verify-every`th, default 1,000):

1. snapshot the registers, RDRAM and the scratchpad;
2. run the C++ on a copy of the registers (guest calls it makes refuse kernel calls and library
   replacements, so nothing outside guest memory changes); snapshot the memory it leaves;
3. put the memory back and run the **original** code from the same state to its return, refusing
   kernel calls, library replacements and the next timed event (VBLANK, timer, GS dump);
4. compare what the caller can see: `$v0` (non-void functions), `$s0-$s7`, `$gp`, `$sp`, `$fp`,
   `$ra` (128 bits each), `$f20-$f31`, all of RDRAM and the scratchpad except the 16 KiB of dead
   stack below the caller's `$sp`.

The original's result is kept, so a verify run follows the same path as a run without native code.
When step 2 or 3 cannot finish, the call is "skipped": everything is put back and the original runs
normally. Mismatches are logged (first five per function) and counted; `--decomp-stop-on-mismatch`
stops the run at the first one. The report lists calls, verified, mismatches and skipped per
function at the end of `boot-run.log`.

**Limits (Observed by design, not measured as harmful):** temporaries (`$at`, `$v1`, `$a*`, `$t*`),
HI/LO and `$f0-$f19` are not compared, because the EE calling convention does not preserve them;
a caller that relied on one would be a compiler property not checked here. A device write made by
the original during step 3 is not undone if that call is then skipped (none of the functions so far
touch devices).

## Native mode (`--decomp native`)

The C++ runs instead of the original. A call costs one instruction of guest time plus the guest
code it calls, so the run's timing differs from the original's; frame-timed input (pad scripts by
vblank) is unaffected. Guest calls may make kernel calls as an interrupt handler would; one that
would block stops the run with the function's name.

## Functions

| Upstream unit | Functions | European entries | Unit test vs. original (real ELF) |
|---|---|---|---|
| `Main/g_data.c` | `datGetDaysSinceApr5`, `datGetTime`, `datGetDaysSkipTarget`, `datGetTimeSkipTarget`, `datGetSkipToTarget`, `datSetDaysSinceApr5`, `datSetTime`, `datSetDaysSkipTarget`, `datSetTimeSkipTarget`, `datSetSkipToTarget`, `datGetFlag`, `datSetFlag` | 0x00170650-0x00170920 | all but `datSetDaysSinceApr5` (calls guest code) |
| `datCalendar.c` | `clndGetMonthFromDaysSinceApr5`, `clndGetDaysSinceStartFromDate`, `clndGetCurrentMonth`, `clndGetDayOfMonthFromDaysSinceApr5`, `clndGetCurrentDay`, `clndGetWeekDay`, `clndGetCurrentWeekDay`, `clndIsHolidayOrSunday` | 0x0017EF60-0x0017F420 | all |

The unit test (`game.decomp`, enabled by `P3FES_MAIN_ELF=<path to main.elf>`) runs each original on
the reference interpreter and the C++ on 2,000 random inputs per function and compares `$v0` and
`gGlobalWork`. Without the variable it checks the C++ on synthetic tables only.

**Observed (2026-12-08, New Game pad script to 220G instructions, the school lobby):** with
`--decomp verify` the 20 functions were reached 189,512 times; 1,946 calls were verified with
**0 mismatches and 0 skipped**. The run log (apart from timings and the decomp lines), the
`--peek` of `gGlobalWork` (calendar and all flags) and the GS memory at 100G, 160G and 219G are
byte-identical to a run without `--decomp`. Most called: `clndGetDaysSinceStartFromDate` 70,494,
`datGetFlag` 58,835, `clndGetWeekDay` 34,654, `datSetFlag` 17,646. Verify mode cost 13 s on a
951 s run.

European data addresses (evidence in `sles55354_decomp.cpp`): `gGlobalWork.flags` 0x0083C59C,
`gGlobalWork.calendarWork` 0x00838B1C, `gNumOfDaysInMonths` 0x005E5DE0, `sHolidays` 0x005E5CC0,
`_gp` 0x007D4FF0.

## Next

* More of `g_data.c` and `datCalendar.c`, then the units the New Game path runs most.
* A count of calls per function on the New Game path, to pick targets by use.
* Struct layouts as real C++ types once several functions share them.
