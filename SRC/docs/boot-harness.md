# Boot harness: `p3fes-run`

Workstream W2 of [continuation-plan.md](continuation-plan.md). Runs the game's EE executable from
its entry point on the **reference interpreter** (not the JIT) with the kernel HLE
([kernel-hle.md](kernel-hle.md)) and the IOP HLE ([iop-hle.md](iop-hle.md)), and records what the
original code needs. It is a research tool: it does not render, play audio or read input.

```
p3fes-run <elf> [--symbols <symbol_addrs.txt>] [--max <instructions>] [--out <dir>]
          [--cycles-per-vblank <n>] [--argv0 <path>] [--disc <extracted disc dir>]
          [--bindings sles55354] [--memcard <folder>] [--peek <addr>:<bytes>]...
          [--reference-interpreter] [--quiet]
          [--decomp native|verify] [--decomp-verify-first <n>] [--decomp-verify-every <n>]
          [--decomp-stop-on-mismatch] [--profile <csv>] [--call-counts <csv>]
```

* `--decomp` (needs `--bindings sles55354`): binds the game functions rewritten as readable C++.
  `native` runs them instead of the original code; `verify` compares sampled calls with the
  original and keeps the original's result ([native-game-code.md](native-game-code.md)).
* `--profile <csv>`: samples where guest time goes. Slices are cut to 1,009 instructions and each
  slice's instructions are counted at the PC where it ends; the CSV lists `pc,instructions,samples`.
  Code run in nested runs (interrupt handlers, kernel callbacks) and inside native replacements is
  not counted. It does not change what the guest does (the New Game peeks are identical); the run
  takes about 25% longer.
* `--call-counts <csv>`: one line per function start, most called first: `pc,calls,name`. Every
  function start stays a fast-interpreter stop, so every call (or jump or fall-through into a
  function; nested runs included) ends a slice and is counted. The log ends with the 25 most called
  functions. It does not change what the guest does (the run's log, apart from the counting lines
  and timings, is identical); a run with it takes longer, every call being a loop pass (observed:
  500M instructions, 2.9 s without, 5.7 s with). For picking conversion targets by use
  ([native-game-code.md](native-game-code.md)).
* `--peek` (repeatable): at the stop, the guest memory range is written to the log as 32-bit
  words (`peek 0x...: ...`). For investigating a stall without a debugger.

* `--bindings sles55354`: bind the native replacements for the SLES-55354 executable
  (docs/function-replacement.md). Without it every function runs as original code.
* `--memcard`: the folder holding the memory card in slot 1 (created if missing; game save data,
  keep it outside the repository). Without it no card is inserted.

* `--disc`: the extracted disc tree (`P3FES-Extracted/disc`), served as `cdrom0:`. Without it every
  disc lookup fails and module loads answer KE_NOFILE.
* `--argv0` defaults to `cdrom0:\SLES_553.54;1`, what the BIOS passes to a disc boot.
* Outputs in `--out`: `boot-run.log` (kernel, SIF, tty lines, stop reason) and `boot-run.json`
  (schema `p3fes.boot-run/1`: stop reason and PC, syscall counts, threads, IOP modules, RPC server
  statistics, distinct MMIO accesses with their first PC, functions in order of first entry; with
  the sound bindings also `libsdr_commands` and `sound_memory` (bytes transferred, non-zero bytes)).

## Loop

Per step: raise due timed interrupts (VBLANK start/end; the pad manager publishes pad records at
VBLANK start) → `Sif::pump()` → stop if the SIF is blocked → deliver pending interrupts or skip
idle time → run a native replacement if the PC is a bound entry (outside delay slots), otherwise
execute one instruction → hand `syscall` exceptions to the kernel. Nested guest calls
(interrupt handlers, custom syscalls) run until they return to the sentinel, with a 50 M
instruction limit each.

"Execute one instruction" is, by default, a slice of the **fast interpreter**
([interpreter.md](interpreter.md#fast-interpreter)): it runs up to the next timed event (VBLANK
start or end, timer interrupt, `--gs-dump` point, `--max`) and stops early before any function
start not yet entered, bound native replacement, the kernel callback return address, any MMIO load
or store, and after COP0/`ctc2`/`vcallms` instructions and anything that stops. Everything the loop
does per step therefore happens at the same retired counts as with one instruction per step, and
the run is the same. While the HLE IOP reboots (`Sif::rebooting()`, counted per `pump()`), slices
are one instruction long. `--reference-interpreter` runs one `Interpreter::step()` per loop pass
instead, for comparisons. The run log ends with a `fast interpreter:` line (loop passes,
instructions on the fast and reference paths, words decoded and re-decoded).

**Observed (2026-12-07, SLES-55354, 1.5 G instructions, same machine):** reference 88 s
(17 M instructions/s), fast interpreter 8.0 s (187 M instructions/s; 20 s before the fast step
was inlined into the slice loop); `boot-run.log` (function
entries with retired counts, MMIO first accesses, tty, final register dump, last 64 PCs),
`boot-run.json` and a `--gs-dump` at 1.4 G are identical between the two apart from wall time.
The same holds for a 6 G run (to the Atlus logo, `--gs-dump` at 5.9 G): reference 204 s, fast
43 s. In the movie phase (12 G) the interpreter is no longer the main cost: the software GS
rasteriser takes about 70 % of the wall time, the fast interpreter about 15 %. (The software
rasteriser has since been replaced by the GPU renderer, see graphics-compatibility.md.)

## Assumptions (recorded, not verified)

* Initial state: `ee::resetPowerOn`, then Status = CU0|CU1|CU2|IM2|IM3|IE, what the BIOS leaves for
  a program started by ExecPS2 (kernel mode, interrupts off until the program's own `ei`).
  **Hypothesis**.
* Time: 1 retired instruction = 1 EE cycle. PAL VBLANK every 5 898 240 cycles (294.912 MHz /
  50 Hz, **Fact** for the clock). VBLANK end at 1/13 of a field after the start: placeholder.
* MMIO not claimed by a device is recorded and reads as 0. Every distinct (address, size,
  direction) appears in the report so missing hardware shows up.

## Current result (SLES-55354)

**Observed:** 6.44 M instructions with `--bindings sles55354`, one VBLANK: crt0 → SDK init → SIF/RPC
init → iopheap, CDVD → IOP reboot with IOPRP310 → 14 module loads → pad init → DBCMAN binds → native
libmc2 init and port registration → graphics initialisation (VIF/GIF resets, VU resets through
FBRST, GS privileged registers at 0x12000000–0x120000E0 written, tty `--->camera raster depth`) →
CDVD init, S-commands and DiskReady (0x8000059C) → CRI file system messages (`### hdd fs get file
object`) → game sound init: native libsdr (remote init, callback init, master volumes and mixer
settings) → Standard Kit settings (effect, depth, master volume) → CRI DTX init, SJRMT attach,
PS2RNA engine init and set-up, 16 IOP stream joints with their remote mirrors, the ADX threads
(docs/cri-adx-replacement.md) → CRI's file system looks for `\DATA.CVM;1` → stop at the bind to the
CD search-file server 0x80000597. 6.80 M instructions. The report lists the libsdr commands under `libsdr_commands`.

**Observed (sector reads, 2026-12-07):** with the search-file and N-command servers on the sector
map (docs/iop-hle.md §5) the game mounts DATA, BGM and BTL (reads of their ISO headers) and then
spun in its file-status poll: CRI's vsync handler (0x00199740 → 0x005430E8, which wakes the CRI file
server threads 4 and 5) never ran. **Fact:** VBLANK-start handler 0x0019EA90, registered before it,
returns -1 (ending the handler chain) unless GS CSR bit 13 (FIELD) is set, and nothing answered the
GS CSR. With the GS privileged registers modelled (docs/graphics-compatibility.md: FIELD alternates
each VBLANK in interlaced mode) the chain reaches CRI's handler every other field.

**Observed (1.5 G instructions, 254 VBLANKs, 121 s on the interpreter):** 72 CD reads (up to 256
sectors each); `sound/v450001.afs` is read one sector per CRI server tick through a 0x800-byte bounce
buffer; then the message manager starts and the game loads `field/table/enemy.bin`,
`field/table/comutbl.bin`, `field/script/npccomu.bf`. No stop: the run ends at the instruction
limit.

**Observed (2.03 G instructions):** after the message managers and `gcm initialize`, the game's
sound code allocates IOP memory with iopheap function 4 (`sceSifAllocSysMemory`, now served). Next
stop at 2.08 G instructions, 352 VBLANKs, 96 CD reads: the libsdr remote call for the Standard Kit
voice transfer into sound memory (called from 0x0051FE00), a stop the native sound replacement
already declares (docs/sound-replacement.md). Serving it needs a model of SPU2 sound memory.

**Observed (voice transfer served, 2026-12-07):** 312 voice transfers (mostly 0x1000 bytes) fill
SPU2 sound memory from 0x5010 to 0x145CA0: 1,273,408 bytes, 1,155,356 of them non-zero (report
field `sound_memory`). Next stop at 2.12 G instructions, 360 VBLANKs: Standard Kit module 1
(SKHSYNTH, the hardware synthesizer), kind 0, sent by 0x0051FEB0 (buffer: +0 0x01000000, +4 0,
+8.. five arguments). Serving it means reading SKHSYNTH.IRX (and the MODHSYN driver below it).
