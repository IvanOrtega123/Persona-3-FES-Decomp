# Native function replacement (`compatibility/hle`)

**Decision (owner, 2026-12-07):** the proprietary IOP drivers the game talks to through SIF
(MC2_S1, the sound drivers, DBCMAN's socket layer) are not emulated and not rewritten module by
module. Instead the **EE libraries linked into the game** that use them are replaced by native code
at their entry points. Labels follow AGENTS.md §15 (Fact, Observed, Hypothesis, Unknown, Decision).

## Mechanism

`hle::FunctionHooks` maps a guest function entry address to a host handler. The executor
(`p3fes-run`, later the JIT dispatcher) asks the table before executing an instruction that is not
in a delay slot. When the PC is a hooked entry:

1. the handler runs, reading arguments from `$a0`–`$a3`, `$t0`–`$t3` and guest memory, and writing
   its result to `$v0` (32-bit values sign-extended, as MIPS keeps them);
2. on `Return`, execution continues at `$ra` (as if the function ran `jr ra`) and one instruction of
   guest time is counted;
3. on `Stop`, the run stops with the handler's reason and the caller's return address.

The original code of a replaced function stays in the image and in the development package; it is
simply not executed. **This is not static recompilation:** no guest code is translated ahead of
time. The handlers are native replacements in the sense of AGENTS.md §1.1, and each one documents
the original behaviour it reproduces.

## Where tables live

* `compatibility/hle`: the reusable table and calling-convention helpers.
* `compatibility/<library>`: the native library (for example `compatibility/libmc2`), written
  against the library's behaviour, not against one executable.
* `game/<executable>`: which addresses of that executable are bound to what. Only these files
  contain addresses; another region (NTSC-U, NTSC-J) gets its own binding file.

A binding file binds **every** entry point of a replaced library that the executable contains:
entry points the game uses run natively, the rest are bound to a handler that stops the run with
the address. So no original code of a replaced library runs by accident.

## Replaced libraries

| Library | Executable | Doc |
|---|---|---|
| libmc2 (memory card) | SLES-55354 | [libmc2-replacement.md](libmc2-replacement.md) |
| Sound libraries | | not yet: the boot has not reached them |

`p3fes-run --bindings sles55354` binds the SLES-55354 table ([boot-harness.md](boot-harness.md)).

## Game code rewritten as C++

The same mechanism carries the game's own functions rewritten as readable C++ (`game/decomp`),
with two extra hook outcomes: `Decline` (run the original code at this entry) and `Resumed` (the
handler already ran the original code to its return). `p3fes-run --decomp native|verify` binds
them; verify mode compares each sampled call with the original. See
[native-game-code.md](native-game-code.md).
