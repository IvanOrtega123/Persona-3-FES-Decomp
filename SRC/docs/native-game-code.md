# Game code as readable C++ (`game/decomp`)

Started 2026-12-08 after New Game reached free roam (docs/input.md, "New Game path"). Labels follow
AGENTS.md §15 (Fact, Observed, Hypothesis, Unknown, Decision).

## Goal

Turn the game's own code (the Atlus part of SLES_553.54, not RenderWare, CRI or the Sony SDK) into
readable C++ that can **replace** the interpreted MIPS function by function, with every replacement
checked against the original code on the interpreter.

**Decision (owner request, 2026-12-08; form confirmed 2026-12-08: native C++ replacements):**
"when New Game works and enters gameplay, the next step is putting the game's code into human
readable code". This changes continuation-plan.md §2, which proposed running only the original
code. AGENTS.md §8.6 allows native replacements "when explicitly required"; this is that request.
The original MIPS stays in the image and in the development package, and `--decomp off` (the
default) runs it unchanged.

**Decision (owner, 2026-12-09):** native C++ is the **main route** to the standalone game; the MIPS
JIT that AGENTS.md required becomes optional, and the reference interpreter stays as the verifier
(AGENTS.md section 1.0). The five phases: porting tools, runtime and file loading, Atlus game code,
RenderWare (in parallel with the game code), native only. Measurements behind the order: the
`--profile` run of 2026-12-08 (RenderWare 37%, Atlus game code 22%, C runtime 22% of executed
instructions on the New Game path).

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
| `Main/g_data.c` (batch 2) | `datGetAcademicPoint`, `datGetCharmPoint`, `datGetCouragePoint`, `datGetPersonaId`, `datGetEquippedPersona`, `datGetUnit`, `datInitUnit`, `datSetLevel`, `datSetHp`, `datSetSp`, `datSetExp`, `datLevelFromExp`, `datGetAiTactic`, `datGetSocialLinkLevel`, `datGetActiveSocialLink`, `datSetActiveSocialLink`, `datGetMoney`, `datSetMoney`, `datAddMoney`, `datGetPartyId`, `datSetPartyId`, `datGetAuxData`, `datSetAuxData`, `datClearAuxData`, `datClearFlagAll` | 0x0016DE20-0x00170B80 | all, on the paths without a failed `K_Assert` |

The unit test (`game.decomp`, enabled by `P3FES_MAIN_ELF=<path to main.elf>`) runs each original on
the reference interpreter and the C++ on random inputs (2,000 rounds for the first batch, 1,000 with
random party records and hero fields for batch 2) and compares `$v0` and the memory from `gPcs` to
the end of `gGlobalWork` (0x00836000-0x00842000). Arguments are passed sign-extended, as the EE ABI
does. Without the variable it checks the C++ on synthetic tables only. Failed-assert paths call
`K_Assert` (guest code that reaches the kernel) and are not unit-tested; the C++ calls the same
guest function with the same file and line.

**Decision:** `datInitUnit` clears the 0x3C-byte `DatUnit` with a native fill instead of calling the
game's `memset` (0x00523648); the result in memory is the same, and the verifier compares all of it.

**Observed (2026-12-08, New Game pad script to 220G instructions, the school lobby):** with
`--decomp verify` the 20 functions were reached 189,512 times; 1,946 calls were verified with
**0 mismatches and 0 skipped**. The run log (apart from timings and the decomp lines), the
`--peek` of `gGlobalWork` (calendar and all flags) and the GS memory at 100G, 160G and 219G are
byte-identical to a run without `--decomp`. Most called: `clndGetDaysSinceStartFromDate` 70,494,
`datGetFlag` 58,835, `clndGetWeekDay` 34,654, `datSetFlag` 17,646. Verify mode cost 13 s on a
951 s run.

**Observed (2026-12-08, same path, `--decomp native`, first 20 functions):** every call ran the C++
only. The run reached the same school-lobby frame: `frame.bmp`, both display buffers and the whole
GS memory at 100G, 160G and 219G, and the `gGlobalWork` peeks, are byte-identical to the run without
`--decomp`. Only the GS upload history inside each dump window differs, because a native call takes
one instruction of guest time instead of the original's count.

**Observed (2026-12-08, same path, `--decomp verify`, all 45 functions):** 33 of them were reached;
every sampled call matched (0 mismatches, 0 skipped). New in batch 2: `datGetAuxData` and
`datSetAuxData` 17,348 calls each, `datSetActiveSocialLink` 6,842, `datSetHp`/`datSetSp` 80 each,
`datInitUnit` 30, and `datGetUnit`, `datSetLevel`, `datSetExp`, `datSetMoney`, `datGetPartyId`,
`datSetPartyId`, `datClearFlagAll`, `datClearAuxData`. The log (apart from paths and the decomp
lines), the peeks and every GS dump are identical to the run without `--decomp`. Not reached before
the school lobby, so checked only by the unit test: the social-stat getters, `datGetPersonaId`,
`datGetEquippedPersona`, `datLevelFromExp`, `datGetAiTactic`, `datGetSocialLinkLevel`,
`datGetActiveSocialLink`, `datGetMoney`, `datAddMoney`.

European data addresses (evidence in `sles55354_decomp.cpp`): `gGlobalWork` 0x00838580 (USA +
0x2380; `flags` at +0x401C = 0x0083C59C, `calendarWork` at +0x59C = 0x00838B1C), `gPcs` base
0x00836390 (party member *n* at + (*n* − 2) × 0x364), `sPlayerExpThreshold` 0x005DE2D0,
`gNumOfDaysInMonths` 0x005E5DE0, `sHolidays` 0x005E5CC0, `_gp` 0x007D4FF0.

## Coverage and profile

`tools/scripts/decomp_coverage.py` reports, for one `p3fes-run` pad-script run, the functions it
entered and the share of executed instructions (with `--profile`) per upstream source unit and
code family, and how many are already bound as C++. It needs a local clone of
Megami-Decomps/p3fes-decomp (kept outside git in `References/p3fes-decomp`, commit `6c03f2f`).

```
python tools/scripts/decomp_coverage.py --log <out>/boot-run.log --profile <out>/profile.csv   --symbols config/symbol_addrs_sles55354.txt --upstream ../References/p3fes-decomp   --bindings game/sles55354/src/sles55354_decomp.cpp --csv <out>/coverage.csv
```

**Observed (2026-12-08, New Game to the school lobby):** 3,398 functions entered; 17.0 billion of
the 220 billion instruction slots executed (the rest is idle until the next frame).

| Family | Functions entered | Bound as C++ | Executed instructions |
|---|---:|---:|---:|
| Atlus game code | 1,031 | 32 | 22.3% |
| RenderWare | 871 | 0 | 36.9% |
| CRI middleware | 632 | 0 | 6.9% |
| Sony SDK | 87 | 0 | 7.6% |
| C runtime | 41 | 0 | 21.8% (`memcpy` 19.7%) |
| Not placed in an upstream file | 736 | 0 | 4.5% |

The `enter` lines count first entries seen by the main loop only, so a function first reached from
an interrupt handler is missing (33 C++ functions were called in the verify run, 32 show here).

## Converter design (phase 1, in progress)

Porting 8,245 functions by hand through `Ref<T>` does not scale, and it makes the code look less
like the upstream C than it has to. The converter instead compiles the upstream C itself as host
C++, with one change to its types.

**Decision (2026-12-09):** game data stays in guest memory, but C++ reaches it through ordinary host
pointers into the guest RAM buffer (`GuestMemory::hostPointer`). Only pointers that are **stored in
guest memory** (struct fields, global pointer variables) change type, to `gptr<T>`: 4 bytes, the
guest address, converting to and from `T*`. Function-pointer fields become `gfn<Sig>`. Locals and
parameters stay `T*`. So structure layouts stay byte-identical to the PS2's, and the C reads like
upstream's (`gGlobalWork.heroMoney = finalMoney;`).

**Observed (experiment, 2026-12-09):** for `src/Main/g_data.c` (5,303 lines), a clang AST pass
(target `mipsel-none-elf`, the upstream include tree) finds 457 pointer-typed fields and globals in
40 headers. Rewritten to `gptr`/`gfn` by source range, the unit compiles as C++20 for x64 with
19 errors, all small C-to-C++ issues (`void *` conversions, `bool`, host `size_t` typedefs, a
function-pointer call). The clang layout dump for `mipsel` gives `DatGlobal` the offsets this
project measured in European code (`calendarWork` +0x59C, `flags` +0x401C, `heroMoney` +0x44DC).

**Built (2026-12-11):** `tools/game-port/port_units.py` converts named upstream units into
`game/port/upstream/` (generated, not committed: it is upstream text plus the converter's edits,
rebuilt from a local clone). `game/port` is the runtime the converted code needs (`p3g.hpp`) and
the library p3fes-run links; `game/sles55354/src/sles55354_port.cpp` binds it to the European
executable. Usage, from the repository root:

```
python -I SRC/tools/game-port/port_units.py --upstream References/p3fes-decomp \
    --out SRC/game/port/upstream --elf P3FES-Extracted/executable/main.elf \
    --eur-symbols SRC/config/symbol_addrs_sles55354.txt --eur-data SRC/config/data_addrs_sles55354.txt \
    --strings-out SRC/game/sles55354/src/generated/port_strings.inc \
    --region-patches SRC/tools/game-port/region_sles55354.json --work SRC/game/port/.port-work \
    Kernel/Kwln/kwlnRoot.c Kosaka/k_data.c h_pad.c Main/OpEd/op_fade.c datCalendar.c Event/mt_evtMain.c \
    Graphics/Model/mdlManager.c itfMesManager.c Main/g_data.c
```

`P3FES_VERIFY_DETAIL=1` makes the verifier list the first differing words (native/original) of a
mismatch.

What the converter does, and why:

* **Source normalization.** It works on a normalized copy of upstream (`.port-work`): Metrowerks'
  `#pragma push`/`pop` become `pack(push)`/`pack(pop)`. Without that clang (and MSVC) ignore the
  pop and a `pack(4)` leaks into every later header (observed: `BrLvpnlWork` came out 0x618 bytes
  instead of 0x620). Metrowerks code-generation pragmas are dropped from the output.
* **Layout checks.** Every structure gets `static_assert`s of its size and field offsets from
  clang's `mipsel` layout dump, so a host layout that differs from the PS2's fails the build.
* **16-byte alignment.** `u_long128` is a plain 16-byte type on the host; the converter puts the
  PS2's alignment on each record clang lays out with alignment above 8
  (`P3G_ALIGNAS(16)` on the definition), except records used inside a packed record. MSVC lets a
  member's own alignment win over `#pragma pack`, so an over-aligned leaf type would change the
  packed records' size (observed for `BcmPanelSlot`/`OpTailWork`).
* **Addresses.** Functions, data and string literals are named by their upstream (USA) address; the
  converter writes the European address tables next to the binding (`generated/*.inc`, not
  committed: the string table holds text from the executable). Functions missing from the function
  map are placed when both neighbours share one offset (`interpolated`) or when the callers'
  European code calls exactly one address between them (`call_site`). A string literal resolves to
  the executable's own copy (found in the European function that uses it), so a pointer guest code
  keeps is the one the original keeps.
* **Exclusions.** A function keeps running as guest code (its C++ body becomes a call to the
  original) when it uses inline assembly, varargs, structures or doubles by value, hardware
  registers, or a global with no known address in this executable (a host copy of guest state
  would drift from the game's), or when clang finds a read of a local that may be uninitialized
  (`-Wconditional-uninitialized`): the original then reads whatever its register held, which C++
  cannot reproduce. Observed: `func_00271ec0` (op_fade.c) has no `default` in a switch and the
  original keeps the caller's `$f20`.
* **Stack frame.** While a converted function runs, the binding lowers `$sp` by the original's
  frame size (its `addiu $sp, $sp, -n`), so guest functions it calls get the stack addresses they
  get under the original.

**Data map correction (2026-12-11):** the shadow verifier showed `gRwAllocatedBytes` written 8
bytes off. `eur_data_map.py` had taken the commonest delta of the nearby strong symbols, which at
the start of a new run of deltas belongs to the run before. It now takes the commonest of those
deltas that the symbol's own accesses show. 258 entries changed; spot checks of string data
(`sKLboxSourceFile` now reads "k_lbox.c", `sFieldRootTaskName` "field root", `sEnv001AdxName`
"ENV_001.ADX", where the old addresses held other text) and `_mips_gp0_value` (now the `$gp`
the executable sets, 0x007D4FF0) agree with the new map.

**Observed (2026-12-11):** `kwlnRoot.c`, `Kosaka/k_data.c`, `h_pad.c` and `Main/OpEd/op_fade.c`
convert and compile with every layout check passing: 64 functions converted, 11 kept as guest
code. The first verify runs on the New Game script found three causes of mismatches, each fixed in
the tools: the stack frame (rule above), the data map's boundary error (above) and the
uninitialized read (exclusions above). Verify run 3 (220 billion instructions, the whole New Game
script): **0 mismatches** in the 45 converted functions that were compared (53 of the 64 were called). Calls the verifier skips
are not compared: at first 8 functions whose converted code stopped (an integer cast to `void*`
taken for a host object, and two functions with no upstream address). Fixed the same day: casts
between integers and pointers go through `p3g::toPtr`/`toInt` (the integer is a guest address,
also for `(void*)(x)` in macro bodies such as `RwRenderStateSet`), and function addresses also
come from upstream's `symbols_recovered.txt` and from `FUN_xxxxxxxx` names. Verify run 5: 0
mismatches, 48 of the 53 converted functions that ran were compared; the other 5 ran once each and
were skipped because they reach a kernel call (disc reads) or a timed event, which verify mode
cannot replay.

**Second batch (2026-12-11):** `datCalendar.c`, `Event/mt_evtMain.c`, `Graphics/Model/mdlManager.c`,
`itfMesManager.c` and `Main/g_data.c` (message windows, models, events, calendar, game data) added
to the four units above: 933 functions converted, 103 kept as guest code; p3fes-run binds 777 of
them (the rest have no European address yet). New converter rules they needed:

* **Old-style definitions** (`f(a, b) int a; u8 b; {`) become prototypes in the normalized copy. A
  narrow parameter arrives promoted, so the prototype takes `int` and the body declares the narrow
  variable from it, as the original callee does.
* **Calls without a prototype** (`int f();`, or no declaration in the unit) go through a variadic
  template thunk; with no declaration at all the result is C's implicit `int`. A function another
  converted unit defines, called without a declaration, is declared with its real prototype.
* **Bit-fields of mixed types** (`s8 day : 6; s16 month : 6;`) share a storage unit on the PS2 but
  not under MSVC; such a run is declared with its widest type when MSVC's packing then gives
  clang's `mipsel` bit positions (checked against the layout dump; two records so far).
* **`bool`** is upstream's own typedef, which differs by unit (`int` in g_data.c, `u8` elsewhere):
  it is spelled `cbool` and keeps its C type.
* **Local pointers whose address is taken** are `gptr<T>`: the callee, often guest code, stores a
  4-byte guest pointer through it.
* **Structures by value:** a function that takes or returns one, or calls one that does, stays
  guest code; no guest call carrying one is generated (the EE passes them in registers in a way
  not yet modelled).
* **Math functions** (`sinf`, `sqrtf`, ...) run the game's own libm as guest code.
* **`extern const` tables** not defined by a converted unit are read from the executable; constants
  a converted unit defines keep their host copy. A table with pointers and no address in this
  executable is dropped (its users stay guest code; its host copy could not be built before the
  guest exists).
* **Block-scope function declarations** move before the function, spelled to match the thunk.

Verify run 6 on the New Game script compared 30,816 calls and found 665 mismatches in 8
functions. Three causes, all in the tools, not in the converted C:

1. A float result is in `$f0`; the verifier compared `$v0` (whatever the original left there). Converted
   functions that return a float now say so, and the verifier compares `$f0` for them.
2. A RenderWare iterator calling the same callback recursively (`mdlFindFrameById` through
   `RwFrameForAllChildren`) returns to the same address with a lower `$sp` first: the reference run
   stopped at that inner return. It now ends at the return address with the entry's `$sp`.
3. Float rounding: the EE FPU rounds toward zero and reads denormals as zero; the host rounds to
   nearest (observed: one-ulp differences in model matrices and in calendar vertex data). Converted
   code now runs with the host unit set to round toward zero with denormals as zero (MXCSR), put back
   while guest code runs (the interpreter computes PS2 floats bit by bit and does not depend on it).
   What still differs: exponent 255 (a number on the PS2, Inf/NaN on the host) and overflow
   (clamps to 0x7FFFFFFF on the PS2). x86-64 only so far.

Verify run 8 had 124 mismatches left, in 2 functions; the cause was in the converter. A local array
handed to guest code was copied to the guest stack with the size of one element (`vertices` given
to `RwIm2DRenderPrimitive`), or of the string it held before the call (`char path[0x100]` filled by
`mdlFileResolvePackPath`). Locals that other code reaches (`&x`, `&x.f[i]`, an array decaying to a
pointer other than for indexing) are now `p3g::StackLocal<T>`, on the guest stack (128 locals in
the nine units). Locals of an anonymous structure type, or with an initializer, stay host objects
(reported).

Verify run 9 had 105 mismatches in 2 functions, which both read fields their C never writes: the
padding words of a local `RwMatrix` copied into a frame (`mdl00317730`), and the UVs of untextured
`RwIm2DVertex` locals (`func_001875f0`). The original reads whatever its stack held there. A
function with stack locals now reserves the original's frame (`p3g::Frame`: the binding has
reserved it when guest code calls in; a call from converted code reserves it), and its locals are
placed from the frame's top down in declaration order. That is where the Metrowerks code keeps
them in the two functions examined: `mdl00317730`'s matrix at `sp+0x50` in a 0x90 frame,
`func_001875f0`'s `local` at `sp+0x190` and `transformed` at `sp+0x160` in a 0x1C0 frame. This is a
**hypothesis checked in two functions**, not a rule known for every function. A function whose
other locals live on the stack can place them elsewhere; the verifier would show it.

The last difference was in the European code itself: `func_001875f0` multiplies each vertex's screen
y by 1.143 (`$gp-0x7BB0`, 0x3F924DD3; `mul.s` at 0x001892A0), and the USA C upstream matches has no
factor. Region differences like this are listed in `tools/game-port/region_sles55354.json`, each
with its evidence, and applied to the converter's working copy (`--region-patches`). A patch must
match its text exactly once, or the conversion stops.

**Verify run 10 (2026-12-12), the whole New Game script, 220 billion instructions: 0 mismatches.**
358 of the bound C++ functions ran. 316 of them were compared on 30,764 calls; 2,046 calls were
skipped (a kernel call or a timed event comes first, which verify mode cannot replay). The other
42 functions ran only in calls that were skipped, so they are not yet checked.

### Third batch (2026-12-12)

Eighteen more units, picked by executed instructions on New Game (`tools/scripts/decomp_coverage.py`):
h_dbprt, frFontRaster, k_clump, k_fldFilter, kwlnTask, kwln, k_sceneDraw, h_malloc, mt_sceneFunc,
mt_scene, h_fade, op_wait, k_fldrc, k_fldFrame, mdlFile, mt_evtMisc, scrScriptProcess,
resrcManager. Four units by use are not converted yet, because upstream's C is not standard C there
(Metrowerks accepts it, clang does not): h_cutin.c (a typedef used without its `struct` tag, an
incomplete array element type), _frFont.c (an undeclared identifier), mdlEffect.c (inline
assembly that is not a string literal, a conflicting prototype) and mt_evtMenu.c (a call with
fewer arguments than its prototype).

New converter and runtime rules, each from a compile error or a verify mismatch:

* **`sizeof` of a pointer is 4.** `sizeof(void*)` and `sizeof(ptr)` become `((size_t)4)`; the host's
  8 broke `H_ChkMem_RwMalloc`, which stores its block address at `aligned - sizeof(void*)`, and so
  every RenderWare allocation after it (verify run 11: 37 functions differed, then a crash).
  Records already have the guest size (their pointer fields are `gptr`).
* **Headers that disagree on a prototype.** Upstream declares some functions with other types in
  other headers (`func_003bd890` returns `CalendarDateTable*` in one, `ComuTableRef*` in another).
  Each unit's call follows the declaration that unit sees; where it differs from the definition
  (typedefs resolved, `canon_type`), the call goes through the guest entry point. MSVC tells the
  two apart by their types; another compiler needs a distinct name. A header's `f();` without a
  prototype for a function converted in another unit also calls through the guest entry point.
* **Tag and typedef with one name** (`struct MtScene` of 0xC bytes, typedef `MtScene` of 0xB0):
  C keeps them apart, C++ does not, so the tag becomes `MtScene_tag` (3 names upstream).
* Inline-assembly helpers in headers (VU0 macros) become a `fail()` body: they have no address of
  their own. VU0 register clobbers are dropped before clang parses the unit. `extern void x[]`
  becomes `unsigned char x[]`. A block-scope `extern` data declaration moves to file scope.
  `(f)(x)` is a direct call. `gptr<T>` converts to `gptr<const T>`; `(u32)` of a `void*` result
  gives its guest address; a guest pointer converts to a code address (`gfn`) explicitly.
* **Stack frames.** Every converted function that calls other code, or keeps locals on the guest
  stack, reserves the original's frame (read from its first instruction), so a guest callee runs at
  the original's `$sp`. In a function with one such local, every aggregate local (array, record) is
  placed in the frame, top down in declaration order, and an aggregate of 16 bytes or more is
  aligned to 16. Observed in `kwlnInitGameData` (0x80 frame: a 0x1C-byte array at sp+0x60, two
  0x14-byte records at sp+0x40 and sp+0x20). A whole-structure read of a local
  (`pc->equipments[0] = standardRecord;`) also keeps it on the guest stack.

**European code that differs from the USA C.** The European executable loads a constant 1.143f
(`$gp-0x7BB0`) in 40 functions, which scales screen y (likely for the PAL screen); the USA C
upstream matches has no factor there. Eight of those 40 are in converted units. Five are patched
in `region_sles55354.json`: `func_001875f0` (verify run 9), `K_FldFilter_InitQuads` (two sites,
verify run 11), `FUN_003a8710` (found by scanning the executable for `lwc1 *, -0x7BB0(gp)`,
before any verify run reached it), `FUN_003a87d0` (one site: the vertex y store `fy + pt->y`
multiplied before `swc1 +4` at 0x003AA558) and `FUN_00388a40` (two sites: `vertices[0].y` from
`top`, `vertices[1].y` from `bottom`, multiplied at 0x0038A664/94).

Two of the eight needed no patch, and their earlier exclusion was wrong: `FUN_003a96b0` is a
12-instruction step dispatch with no site of its own, and `H_Dbprt_CalculateScreenZ` is pure
camera-plane z math with none either. The sites counted in their spans (`31` and `5` in the
keep_as_guest notes of 2026-12-12) belong to *other* functions between two mapped starts
(`0x003AB250`-`0x003B0FF0`: the ItfMes frame builders; `0x001052B0`+: the H_Dbprt log family),
which have no USA->EUR mapping yet, so nothing bound reads them and they run as guest code;
when those functions are mapped, each site needs its own patch. The eighth, `H_Dbprt_Main`, is
guest code still (it reads a global with no known address). The other 32 functions are not
converted.

**Kept as guest code, cause not found yet** (`keep_as_guest` in `region_sles55354.json`, each with
what the verifier showed): `kwlnInitGameData` (copies a record whose field +0x10 the C never sets,
so it copies what the stack held, which converted callers do not reproduce), `FldRc_CreateResourceFromPath`,
`FUN_003a9080` and `itfMesFlushPending` (message-window frame records differ in one pattern),
`H_Fade_Main` and `kwlnTaskUpdate`. With `kwlnTaskUpdate` converted, one task
update reached through it wrote 2D vertex data the original did not; as guest code, every task
update is compared on its own and none differs. A function a converted function reaches through a
guest call is not compared separately, which is why that one is not identified yet.

**A wrong European data address.** Verify run 12 found `MT_Scene_GetCurveLength` returning a curve
36 times too long: `gSceneCurveStep` was mapped to 0x007CD3B8 by interpolation (`votes:0/2`),
which holds 0.35f; the European code reads `$gp-0x7C08` = 0x007CD3E8, 0.05f (1/20, the step
count). The entry in `config/data_addrs_sles55354.txt` now cites that load. 407 data entries are
interpolated like it; converted code that reads one is only as right as the entry, and the
verifier catches it only on a path a script takes.

**A data-address audit (2026-12-12).** `tools/scripts/eur_data_check.py` checks the data map
against the European code's own loads: it decodes every `lui`+`addiu`/`ori`-formed and `$gp`-relative
address the European functions reach and grades each entry `confirmed` (its own naming
functions load exactly it), `accessed` (some other code does) or `unconfirmed` (nothing does,
with the candidates its naming functions load near it). Over the whole map: 858 confirmed,
373 accessed, 87 unconfirmed. The 404 interpolated entries the converted units read were each
audited; four kinds of wrong entries were found and corrected (each now carries an `evidence:code`
citation in `config/data_addrs_sles55354.txt`):

* `kKwlnPluginData00`-`32` (33 entries): the whole plugin-data run is at USA + 0x2280, not the
  +0x22B0 of the data around it (a boundary between runs, as `gRwAllocatedBytes` was). Every
  blob's base load is in `kwlnInitRenderer`, and the flags argument of each `KWLN_REGISTER`
  confirms the order.
* `gCtypeClassTable` is 0x007C0C88: `FldRc_CreateResourceFromPath` loads `0x007C0C88[cursor[k]]`
  (digits 0x30-0x39 hold 0x04, `CTYPE_DIGIT`), while the interpolated 0x007C0C78 held 16-bit
  `is*` data.
* `func_004ba2a0`/`func_004bad50` are 0x004BC4E0/0x004BCF90: the callback and cleanup arguments
  of the `func_004ccd50(&DAT_007cc10c, ...)` call at 0x00199638-44 (its callee 0x004CEF90 and
  `a0` both carry the +0x2240/+0x2380 deltas of their runs).

None of the corrections changes what converted code does: `kKwlnPluginData26` and
`gCtypeClassTable` are read only by functions kept as guest code (`kwlnInitRenderer`,
`FldRc_CreateResourceFromPath`), and the two function entries go through the function map, which
already had the loads' addresses. `gPcLevelStats`, also interpolated and read by converted
`g_data.cpp`, was checked by hand and is right: `datGetBaseMaxHp` forms `lui 0x5E / addiu
-0x1BCC` = 0x005DE434, which is the base minus the 44-byte row stride the compiler folded in
(`gPcLevelStats[level-1][pcId]`), so the base is 0x005DE460, right after `sPlayerExpThreshold`
(0x005DE2D0 + 0x18C). The neighbour-access grade that misled the entries above accepted a
neighbour's load inside a span, so an entry can be graded with a delta its own functions never
form; the audit tool is the check for that.

**Verify run 13 (2026-12-12), the whole New Game script, 220 billion instructions: 0 mismatches.**
27 units convert (1,546 functions); 653 bound C++ functions ran, 574 of them were compared on 70,852
calls, and 4,962 calls were skipped (a kernel call or a timed event comes first). The other 79
functions ran only in skipped calls, so they are not yet checked.

### Fourth batch (2026-12-12): the data map audited, the PAL screen-y patches finished

The data map audit (above) corrected 36 entries; the PAL 1.143f patches covered `FUN_003a87d0`
and `FUN_00388a40`, and two wrong `keep_as_guest` entries came out
(`FUN_003a96b0`, `H_Dbprt_CalculateScreenZ`: no site of their own). 1,549 functions convert.

**Verify run 14, the New Game script with that binding (stopped at a 300-billion instruction
cap): 3 mismatches, all in `func_0031be80`** (EUR 0x0031D9D0, mdlFile.c): 654 bound C++ functions
ran, 87,945 calls were compared, 3 of `func_0031be80`'s 14 calls mismatch in `$v0` (native 1,
original 0). The cause is not the bindings changed today: `func_0031be80`'s own call chain walks a
ten-entry listed-id array through upstream's **nonmatching** `mdlFileFindListedCategory`, whose
loop reads `ids[index]` for `index < 20` — entries 10..19 read the frame words *behind* the
array, as upstream's own comment spells out ("a port must give the walk real words to read: an
optimiser ... 'finds' a category for every type 5 model"). MSVC's optimised walk finds a category
where the original's frame words hold none, so the converted function returns 1. The function
stays as guest code (`region_sles55354.json`, `keep_as_guest`), as `kwlnInitGameData` does for the
same class of stack-garbage reads.

**Verify run 15 (2026-12-12), the whole New Game script with `func_0031be80` as guest code:
0 mismatches.** 352 billion instructions retired (the script's natural end, the pad script runs
dry and the deadlock detector stops the run), 1,406 readable C++ functions bound, 654 of them ran,
98,893 calls compared, 5,554 skipped.

**Picking targets by use (2026-12-12).** `--call-counts` over the New Game script (300 billion
instruction cap, 85% of the script's vblanks): 381,666,463 calls into 3,399 functions. Of the
calls into not-yet-converted units, the share is vendor code, which AGENTS.md replaces at API
boundaries rather than converts: RenderWare ~175M (`rwcore.c` 89M, `cri_adx.c` 47M belongs to CRI,
`rpusrdat.c` 32M, `rwplcore.c` 24M, `rpworld.c` 17M), CRI ~70M, the C runtime 18.6M (`strcmp` 9M,
`memcpy` 3.6M), the Sony SDK ~13M. The hottest Atlus units still unconverted:

| Unit | Calls | Functions | Note |
|---|---:|---:|---|
| `h_cdvd.c` | 12,408,777 | 18 | the CDVD poll loop (`H_Cdvd_Read`, `H_Cdvd_IsFileLoaded` 6.2M each) |
| `_frFont.c` | 1,394,563 | 18 | not convertible: upstream's C is not standard C (undeclared identifier) |
| `h_cutin.c` | 1,116,026 | 21 | not convertible: upstream's C is not standard C (a typedef without its `struct` tag, incomplete array elements) |
| `fmGslCont.c` | 261,198 | 5 | convertible |
| `Graphics/Model/mdlEffect.c` | 232,806 | 44 | not convertible: inline asm not a literal, a conflicting prototype |
| `Kosaka/Field/k_event.c` | 125,414 | 13 | convertible |
| `Event/mt_evtMenu.c` | 122,924 | 4 | not convertible: a call with fewer arguments than its prototype |
| `h_sfdply.c` | 116,695 | 14 | the Sofdec movie player |

### Fifth batch (2026-12-24): by use, h_cdvd.c and three more units

Four units convert (`h_cdvd.c`, `fmGslCont.c`, `Kosaka/Field/k_event.c`, `h_sfdply.c`;
`h_cutin.c` is not clang-parsable, as the table now says): 1,635 functions port, 1,488 bound
(45 hand-written, 1,443 converted). Two new converter findings on the way:

* A **trailing record-aligned attribute** (`struct X { ... } __attribute__((aligned(N)));`,
  no declarator) is appertained to the record by GCC and Metrowerks (sizeof includes the padding)
  but applied to no declarator by clang, so the layout dump kept the natural size and the first
  build of `h_cdvd.c` failed its own `HCdvdStreamSlot` asserts. The normalizer now moves it to
  the tag; `h_cdvd.c`'s quadword position record (sizeof 16, `unk20` at 0x20) builds and checks.
* `H_Cdvd_ParseArchive` stays **guest code**: its cache fill (`func_00102030`) memcpy's 128 bytes
  from a stack-local path buffer, past the terminator, so the original stores its frame's
  leftover bytes (`$gp`, CRI pointers) where the converted `StackLocal` holds zeros. Verify
  probe: 66 RAM bytes differ in `sCdvdCache` entry 27's path tail. As `func_0031be80`: the
  original's stack history is not reproducible.
* `H_Cdvd_ReadSync` stays **guest code**: a synchronous-read busy wait. In a verify shadow
  nothing advances the disc-read state the loop waits for, and a pass that takes no guest call
  never reaches a refusal, so the shadow never returns (the first full run hung there, ~1.5G
  instructions, no log growth; with it as guest code the same point passes).

**Verify run 16 (2026-12-24), the whole New Game script with the fifth batch bound: 0 mismatches.**
The same natural script end as run 15 (352,355,413,070 instructions, 59,739 vblanks, byte-exact
retired count), 1,488 functions bound, 703 of them ran, 117,239 calls compared, 5,823 skipped.

### Sixth batch (2026-12-24): the ItfMes frame builders aligned and patched

The biggest unmapped stretch of the function map was the ItfMes frame builders
(`0x003AB250`-`0x003B0FF0`, the 31 1.143f sites of the fourth batch). `p3fes-funcmap` cannot place
them: it only knows upstream's `config/symbol_addrs.txt` functions, and this stretch holds 99
reference functions of which 34 exist only as `// FUN_` definitions in the C, so every span rule
fails. `tools/scripts/eur_func_match.py` aligns such a stretch monotonically and scores each
pair by the overlap of already-mapped callers and callees. The ItfMes stretch: **99 reference
functions, 99 target starts, all 99 aligned** in four delta runs (+0x1BA0 21, +0x1BE0 1, +0x1C60 3,
+0x1C90 74), 96 functions size-identical, and exactly three grown by the PAL 1.143f insertions
(`FUN_003aa720` +0x40 = 8 sites, `FUN_003aaae0` +0x80 = 17, `FUN_003abb10` +0x30 = 6; 31 in all,
the count the fourth batch left open). The reviewed placements live in
`config/func_placements_sles55354.json`, applied by `port_units.py --extra-placements`.

The three site-carrying builders are patched in `region_sles55354.json` (the patch format gained
`all: true` for a difference repeated across branches): `FUN_003aa720` scales its eight
`sprite->y = (float)(top + corners[odd])` stores, `FUN_003abb10` its six
`sprite->y = (f32)(y1 + 0x8x)` stores. `FUN_003aaae0` stays guest code: it reads
`DAT_006a2080`, a global with no address in this executable. 1,635 functions port, 1,552 bound
(45 hand-written, 1,507 converted).

**Verify run 17 (2026-12-24), the whole New Game script: 0 mismatches.** The same natural script
end (352,355,413,070 instructions retired, byte-exact), 1,552 functions bound, 709 of them ran,
117,628 calls compared, 6,105 skipped.

### Seventh batch (2026-12-25): the script units

The script stretch (`0x0035C200`-`0x00360D40`) turned out simpler than the matcher suggested:
**every one of its 88 reference functions is one uniform +0x1B50 run** (none missing, no extra
target starts), independently proven by the 35-entry `sCodeFuncTable` (USA `0x0069D3E0`, EUR
`0x0069F690`): every `CodeFunc_` entry pairs at +0x1B50. The monotone `eur_func_match` alignment
had been off by one in the middle on zero-evidence pairs - the dispatch table is the ground truth.
`scrTraceCode.c`, `scrComuCommand.c` and `scrCommonCommand.c` convert (99 more functions; 1,733
ported). Two new converter findings on the way:

* A unit that declares a function **variadic** (upstream's lazy `f(int, ...)`) while the defining
  unit converts it with fixed parameters (`FUN_003a4220`, `FUN_003a4010`): C++ mangles the two
  declarations apart, so the unit's calls cannot be direct. They now go through a per-unit template
  thunk to the guest entry (which is bound to the converted function, so it still runs as C++),
  and the prototype-mismatch rule no longer stops at a definition in another unit.
* **`scrScriptProcess` and `scrTraceCode` stay guest code**: their verify trees can never compare
  exactly. The interpreter loop sequences guest commands, and a guest command that copies
  uninitialized locals (`k_dungeon.c` `FUN_001c2160`'s `SocialLinkSequenceData`: 16 of 28 bytes
  unset, copied by `adminiChangeSeq` into the sequence request) overlays the stack leftovers of
  the *previous* command - which, when it is bound C++, leaves no guest stack frame where the
  original's guest chain left its frame bytes (verify run 18: 6 bytes at 0x013AA680, native
  `&gWorkPads[1]`/`0x0078E1F0` against the original's `0x33`/0 - `scrCommand_LOAD_RESOURCE`'s
  frame leftovers). As `kwlnInitGameData`: the original's stack history is not reproducible. The
  interpreter loop stays original; every command, `CodeFunc` and helper it dispatches stays bound
  and verified on its own calls.

**Verify run 19 (2026-12-25), the whole New Game script: 0 mismatches.** The same natural script
end (352,355,413,070 instructions retired, byte-exact), 1,643 functions bound, 732 of them ran,
119,767 calls compared, 6,104 skipped. 30 of the script-batch functions ran on the path (37,198
calls, 2,060 compared, 0 mismatches).

### Eighth batch (2026-12-27): by use, nine more units, and four runtime fixes

The next tier of the counts table converts: `h_cursor.c`, `h_permixefc.c`, `dds3Process.c`,
`h_snd.c`, `admini.c`, `k_draw.c`, `k_dungeon.c`, `y_timeLimit.c`, `datCalc.c` (319 more
functions; 2,052 ported, 1,950 bound). `fclMisc.c` is unity-build C (no includes at all - its
types come from the Metrowerks unity build) and stays out. The batch surfaced four runtime
issues, each fixed in the tools or the runtime:

* **Static-initialization order:** a converted unit's file-scope table of guest function pointers
  (`admini.c`'s `gAdminiSeqTable`) is initialized at load time, but the address resolver is
  installed at runtime - `p3fes-run` crashed before `main` (fail-fast, no log). `gfn`
  construction now defers: parked, and written when the resolver is installed (an unresolvable
  entry aborts at startup with its name; it must not silently read as NULL, which game code
  tests for).
* **Cross-unit calls to excluded functions:** an excluded function's guest-call stub is visible
  only in its own unit; a call from another unit without a visible declaration now gets its own
  per-unit thunk (before, only unported functions did).
* **Wild pointer arguments:** `hostOf`'s fallback reinterprets an out-of-RDRAM guest address as a
  host pointer - a verify shadow dereferencing it crashed the process. Pointer arguments now go
  through `argPtr`, bounded like guest memory: a wild address fails the call with the address
  instead of crashing.
* **Alignment of whole-structure copies:** `KDraw_MatrixPitchDeg`'s `normalized = *matrix`
  compiled to `movaps` (16-byte aligned SSE) trusting `RwMatrix`'s declared alignment - but a
guest instance can sit at any 8-byte address (RenderWare packs matrices into frames; Metrowerks
  emitted `lw`/`sw` for such copies; observed: the matrix at 8-mod-16, host fault at the
  instruction). The converter now rewrites every whole-structure assignment (572 across the
  port) to `p3g::copyAssign` (memcpy), which carries no alignment assumption.
* `FUN_0045c530` (the name-grid cursor pulse) stays guest code: its verify shadow wrote the
  pulse-track entry floats (0.002f/0.691f/0.01f at scratchpad 0x70000260 and 0x700002E0) where
  the original leaves 0x00040000/0 - the track state machine takes a different path. Cause open
  (found before the alignment fix; it may be the same `movaps` class on the scratchpad track).

**Verify run 20 (2026-12-27), the whole New Game script: 0 mismatches.** The same natural script
end (352,355,413,070 instructions retired, byte-exact for the sixth consecutive run), 1,950
functions bound, 804 of them ran, 126,674 calls compared, 6,768 skipped.

Still open:

* **Semantics:** game code is compiled with wrapping signed arithmetic; division by zero and
  shift counts follow MIPS through helpers where upstream relies on them. The verifier checks the
  result either way. Floats: see cause 3 above; the compiler may also fold constant expressions
  with round-to-nearest.
* **Casts inside macros** are not inserted (32 in the four units); C++ conversions on the runtime
  types (`gfn` arguments, `void*` results, enum `++`) cover the ones seen so far.
* **Excluded:** the vendor trees (`src/rw`, `src/cri`, `src/sce`) are not converted; they are
  replaced at their API boundaries (plan phases 2 and 4). Upstream is CC0; converted units keep its
  names and comments and cite it.

## Next

* Audit the 87 unconfirmed data entries that no converted unit reads yet (each needs its own
  hand check as above, before its unit converts).
* Find the functions kept as guest code above (the verifier's causes are still open), and when
  the H_Dbprt log family gets USA->EUR addresses, patch each of its 1.143f sites before binding
  them (the ItfMes builder family is done: aligned, patched and verified; the script stretch is
  done: a uniform +0x1B50 run). Use `tools/scripts/eur_func_match.py` and the dispatch-table
  cross-check for the remaining unmapped stretches.
* Compare converted functions reached through guest calls from converted code (now skipped), so a
  difference points at the function that makes it.
* Pad scripts past New Game (first battle, Tartarus, save and load) so more of the converted code
  is compared; a save made in a live run (`--window`) would let a script start from Continue -
  no run has reached a save point yet, so no savegame exists to shorten later runs.
* Struct layouts as real C++ types once several functions share them.
