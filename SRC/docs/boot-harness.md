# Boot harness: `p3fes-run`

Workstream W2 of [continuation-plan.md](continuation-plan.md). Runs the game's EE executable from
its entry point on the **reference interpreter** (not the JIT) with the kernel HLE
([kernel-hle.md](kernel-hle.md)) and the IOP HLE ([iop-hle.md](iop-hle.md)), and records what the
original code needs. It is a research tool: it does not render, play audio or read input.

```
p3fes-run <elf> [--symbols <symbol_addrs.txt>] [--max <instructions>] [--out <dir>]
          [--cycles-per-vblank <n>] [--argv0 <path>] [--disc <extracted disc dir>]
          [--bindings sles55354] [--memcard <folder>] [--quiet]
```

* `--bindings sles55354`: bind the native replacements for the SLES-55354 executable
  (docs/function-replacement.md). Without it every function runs as original code.
* `--memcard`: the folder holding the memory card in slot 1 (created if missing; game save data,
  keep it outside the repository). Without it no card is inserted.

* `--disc`: the extracted disc tree (`P3FES-Extracted/disc`), served as `cdrom0:`. Without it every
  disc lookup fails and module loads answer KE_NOFILE.
* `--argv0` defaults to `cdrom0:\SLES_553.54;1`, what the BIOS passes to a disc boot.
* Outputs in `--out`: `boot-run.log` (kernel, SIF, tty lines, stop reason) and `boot-run.json`
  (schema `p3fes.boot-run/1`: stop reason and PC, syscall counts, threads, IOP modules, RPC server
  statistics, distinct MMIO accesses with their first PC, functions in order of first entry).

## Loop

Per step: raise due timed interrupts (VBLANK start/end; the pad manager publishes pad records at
VBLANK start) → `Sif::pump()` → stop if the SIF is blocked → deliver pending interrupts or skip
idle time → run a native replacement if the PC is a bound entry (outside delay slots), otherwise
execute one instruction → hand `syscall` exceptions to the kernel. Nested guest calls
(interrupt handlers, custom syscalls) run until they return to the sentinel, with a 50 M
instruction limit each.

## Assumptions (recorded, not verified)

* Initial state: `ee::resetPowerOn`, then Status = CU0|CU1|CU2|IM2|IM3|IE, what the BIOS leaves for
  a program started by ExecPS2 (kernel mode, interrupts off until the program's own `ei`).
  **Hypothesis**.
* Time: 1 retired instruction = 1 EE cycle. PAL VBLANK every 5 898 240 cycles (294.912 MHz /
  50 Hz, **Fact** for the clock). VBLANK end at 1/13 of a field after the start: placeholder.
* MMIO not claimed by a device is recorded and reads as 0. Every distinct (address, size,
  direction) appears in the report so missing hardware shows up.

## Current result (SLES-55354)

**Observed:** 1.43 M instructions with `--bindings sles55354`: crt0 → SDK init (kernel patches,
thread 2) → SIF/RPC init → iopheap, CDVD → IOP reboot with IOPRP310 → 14 module loads → pad init →
DBCMAN binds → native libmc2 init and port registration → graphics initialisation writes VIF1/VIF0
FBRST (0x10003C10, 0x10003810) and GIF CTRL (0x10003000), then stops at a `ctc2` to a VU control
register with side effects (0x004D8D74 in func_004D8D50): VU/VIF reset belongs to W5/W6. No VBLANK
has been reached yet; the game has not asked for card information yet.
